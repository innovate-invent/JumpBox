/* hid-windows.c - USB HID channel on Windows
 *
 * Copyright 2026 The JumpBox authors
 *
 * Windows gives each top-level collection of a HID device an interface that
 * ReadFile() and WriteFile() move reports through, with its own driver:
 * https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/
 */
#ifdef __x86_64__
// Cosmopolitan's own functions, such as tprecode16to8(), need this before
// its headers.
#define _COSMO_SOURCE
#include <cosmo.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "libc/nt/createfile.h"
#include "libc/nt/dll.h"
#include "libc/nt/enum/accessmask.h"
#include "libc/nt/enum/creationdisposition.h"
#include "libc/nt/enum/fileflagandattributes.h"
#include "libc/nt/enum/filesharemode.h"
#include "libc/nt/errors.h"
#include "libc/nt/files.h"
#include "libc/nt/runtime.h"
#include "libc/nt/struct/overlapped.h"
#include "libc/nt/thread.h"

#include "hid.h"

#define WINDOWS_API __attribute__((__ms_abi__))
// LoadLibraryEx(): only from System32, never from beside this program.
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x800
// OVERLAPPED's Internal while a transfer is on its way.
#define STATUS_PENDING 0x103
// HidP_GetCaps() and its like, from hidpi.h.
#define HIDP_STATUS_SUCCESS 0x00110000
#define HIDP_INPUT 0
// Writes that may be on their way to the device at once.
#define HID_WRITES 32
// Reports Windows keeps between reads, the most it allows.
#define HID_INPUT_BUFFERS 512
// How long closing waits for writes on their way, which hold the link
// layer's last packets, and then for cancelled transfers.
#define HID_CLOSE_WAIT 1000 /* ms */

// GUID, and HIDD_ATTRIBUTES, HIDP_CAPS, and the start of HIDP_VALUE_CAPS and
// HIDP_BUTTON_CAPS, which are alike, from hidsdi.h and hidpi.h in the Windows
// Driver Kit.
struct guid {
  uint32_t Data1;
  uint16_t Data2, Data3;
  uint8_t Data4[8];
};
struct hidd_attributes {
  uint32_t Size;
  uint16_t VendorID, ProductID, VersionNumber;
};
struct hidp_caps {
  uint16_t Usage, UsagePage, InputReportByteLength, OutputReportByteLength,
    FeatureReportByteLength, Reserved[17], NumberLinkCollectionNodes,
    NumberInputButtonCaps, NumberInputValueCaps, NumberInputDataIndices,
    NumberOutputButtonCaps, NumberOutputValueCaps, NumberOutputDataIndices,
    NumberFeatureButtonCaps, NumberFeatureValueCaps, NumberFeatureDataIndices;
};
_Static_assert(sizeof(struct hidp_caps) == 64, "HIDP_CAPS is 64 bytes");
struct hidp_control_caps {
  uint16_t UsagePage;
  uint8_t ReportID, rest[69];
};
_Static_assert(sizeof(struct hidp_control_caps) == 72, "HIDP_VALUE_CAPS is 72 bytes");

// Cosmopolitan imports none of these.
static struct {
  void WINDOWS_API (*GetHidGuid)(struct guid *guid);
  uint8_t WINDOWS_API (*GetAttributes)(int64_t file, struct hidd_attributes *attributes);
  uint8_t WINDOWS_API (*GetPreparsedData)(int64_t file, void **preparsed);
  uint8_t WINDOWS_API (*FreePreparsedData)(void *preparsed);
  uint8_t WINDOWS_API (*SetNumInputBuffers)(int64_t file, uint32_t buffers);
  int32_t WINDOWS_API (*GetCaps)(void *preparsed, struct hidp_caps *caps);
  int32_t WINDOWS_API (*GetValueCaps)(int type, struct hidp_control_caps *controls,
    uint16_t *count, void *preparsed);
  int32_t WINDOWS_API (*GetButtonCaps)(int type, struct hidp_control_caps *controls,
    uint16_t *count, void *preparsed);
} hid;
// flags 0 is CM_GET_DEVICE_INTERFACE_LIST_PRESENT.
static uint32_t WINDOWS_API (*get_interface_list_size)(uint32_t *len,
  const struct guid *guid, const char16_t *instance, uint32_t flags);
static uint32_t WINDOWS_API (*get_interface_list)(const struct guid *guid,
  const char16_t *instance, char16_t *list, uint32_t len, uint32_t flags);

// A read or write, with its report, number included.
struct transfer {
  struct NtOverlapped overlapped;
  int pending;
  unsigned char report[1 + HID_REPORT_MAX];
};

struct hid_windows {
  int64_t file;
  // The process that opened it, the only one that can use it.
  int pid;
  struct transfer in, out[HID_WRITES];
};

static int load_functions(void)
{
  static const char *const names[] = {
    "HidD_GetHidGuid", "HidD_GetAttributes", "HidD_GetPreparsedData",
    "HidD_FreePreparsedData", "HidD_SetNumInputBuffers", "HidP_GetCaps",
    "HidP_GetValueCaps", "HidP_GetButtonCaps",
  };
  _Static_assert(sizeof(names) == sizeof(hid), "one name for each member");
  int64_t dll, cfgmgr32;
  void *f;
  int i;

  if (get_interface_list) return 0;
  dll = LoadLibraryEx(u"hid.dll", 0, LOAD_LIBRARY_SEARCH_SYSTEM32);
  cfgmgr32 = LoadLibraryEx(u"cfgmgr32.dll", 0, LOAD_LIBRARY_SEARCH_SYSTEM32);
  errno = ENOSYS;
  if (!dll || !cfgmgr32) return -1;
  for (i = 0; i < sizeof(names) / sizeof(*names); i++) {
    if (!(f = GetProcAddress(dll, names[i]))) return -1;
    memcpy((char *)&hid + i * sizeof(f), &f, sizeof(f));
  }
  if (!(get_interface_list_size = GetProcAddress(cfgmgr32, "CM_Get_Device_Interface_List_SizeW")))
    return -1;
  get_interface_list = GetProcAddress(cfgmgr32, "CM_Get_Device_Interface_ListW");

  return get_interface_list ? 0 : -1;
}

// Record how starting t went.
static int started(struct transfer *t, int ok)
{
  if (!ok && GetLastError() != kNtErrorIoPending) {
    errno = EIO;
    return -1;
  }
  t->pending = 1;

  return 0;
}

static int start_read(struct hid *h)
{
  struct hid_windows *w = h->priv;

  w->in.overlapped = (struct NtOverlapped){0};

  return started(&w->in, ReadFile(w->file, w->in.report, 1 + h->in_size, 0,
    &w->in.overlapped));
}

// Whether t has finished: 1 with the bytes it carried, 0 if not, or -1 with
// errno set if it failed, as when the device has gone.
static int finished(struct hid *h, struct transfer *t, uint32_t *carried)
{
  struct hid_windows *w = h->priv;

  // As the SDK's HasOverlappedIoCompleted() does.
  if (*(volatile uintptr_t *)&t->overlapped.Internal == STATUS_PENDING) return 0;
  t->pending = 0;
  if (!GetOverlappedResult(w->file, &t->overlapped, carried, 0)) {
    errno = EIO;
    return -1;
  }

  return 1;
}

static ssize_t read_report(struct hid *h, void *buf)
{
  struct hid_windows *w = h->priv;
  uint32_t carried = 0;
  int rc;

  if ((rc = finished(h, &w->in, &carried)) <= 0) return rc;
  if (carried > 1) memcpy(buf, w->in.report + 1, carried - 1);
  if (start_read(h)) return -1;

  return carried > 1 ? carried - 1 : 0;
}

static int write_report(struct hid *h)
{
  struct hid_windows *w = h->priv;
  struct transfer *t;
  uint32_t carried;
  int i;

  for (i = 0; i < HID_WRITES; i++) {
    t = &w->out[i];
    // A report the device was too slow to take is lost, and sent again by
    // the link layer. A device that has gone fails the reads.
    if (t->pending && !finished(h, t, &carried)) continue;
    memcpy(t->report, h->report, 1 + h->out_size);
    t->overlapped = (struct NtOverlapped){0};

    return started(t, WriteFile(w->file, t->report, 1 + h->out_size, 0,
      &t->overlapped)) ? -1 : 1;
  }

  return 0;
}

// Wait for the writes on their way, and with reading the read too. Returns
// whether any is left.
static int wait_transfers(struct hid *h, int reading)
{
  struct hid_windows *w = h->priv;
  int waited, i, left;
  uint32_t carried;

  for (waited = 0;; waited++) {
    left = reading && w->in.pending && !finished(h, &w->in, &carried);
    for (i = 0; i < HID_WRITES; i++)
      left |= w->out[i].pending && !finished(h, &w->out[i], &carried);
    if (!left || waited == HID_CLOSE_WAIT) return left;
    poll(0, 0, 1);
  }
}

static void close_device(struct hid *h)
{
  struct hid_windows *w = h->priv;
  int left;

  // A forked child doesn't have the handle.
  if (w->pid != getpid()) return;
  wait_transfers(h, 0);
  CancelIoEx(w->file, 0);
  left = wait_transfers(h, 1);
  CloseHandle(w->file);
  // Windows may still write to the memory of what is left.
  if (!left) free(w);
}

// Whether a collection's input reports have numbers.
static int has_report_numbers(void *preparsed, const struct hidp_caps *caps)
{
  int values = caps->NumberInputValueCaps, numbered = 1;
  uint16_t count = values ? : caps->NumberInputButtonCaps;
  struct hidp_control_caps *controls;

  if (!count || !(controls = calloc(count, sizeof(*controls)))) return 1;
  if ((values ? hid.GetValueCaps : hid.GetButtonCaps)(HIDP_INPUT, controls,
      &count, preparsed) == HIDP_STATUS_SUCCESS) numbered = !!controls->ReportID;
  free(controls);

  return numbered;
}

// Take the reports' sizes from the interface open as file, if it is on the
// device and one to use. Returns 0 or -1.
static int query_interface(struct hid *h, int64_t file, int vendor, int product)
{
  struct hidd_attributes attributes = {.Size = sizeof(attributes)};
  struct hidp_caps caps;
  void *preparsed;
  int rc = -1;

  if (!hid.GetAttributes(file, &attributes) || attributes.VendorID != vendor
      || attributes.ProductID != product
      || !hid.GetPreparsedData(file, &preparsed)) return -1;
  if (hid.GetCaps(preparsed, &caps) == HIDP_STATUS_SUCCESS
      && caps.UsagePage >= HID_USAGE_PAGE_VENDOR
      && !has_report_numbers(preparsed, &caps)) {
    // Both count the number's place, which is there even without one.
    h->in_size = caps.InputReportByteLength - 1;
    h->out_size = caps.OutputReportByteLength - 1;
    if (h->in_size > 0 && h->in_size <= HID_REPORT_MAX && h->out_size > 0
        && h->out_size <= HID_REPORT_MAX) rc = 0;
  }
  hid.FreePreparsedData(preparsed);

  return rc;
}

// Whether Windows' name for a USB device's interface, such as
// \\?\HID#VID_1209&PID_0001#6&1a2b3c4d&0&0000#{...}, has these IDs.
static int path_has_ids(const char16_t *path, int vendor, int product)
{
  char path8[512], want[32];

  tprecode16to8(path8, sizeof(path8), path);
  snprintf(want, sizeof(want), "VID_%04X&PID_%04X", vendor, product);

  return !!strcasestr(path8, want);
}

// Open the interface that Windows calls path, if it is one to use.
static int open_path(struct hid *h, const char16_t *path, int vendor, int product)
{
  struct hid_windows *w;
  int64_t file;
  int rc;

  // Without asking to read or write, any interface can be looked at, even a
  // keyboard, which Windows keeps to itself, but not one that a program has
  // open without sharing it, as this one does.
  file = CreateFile(path, 0, kNtFileShareRead | kNtFileShareWrite, 0,
    kNtOpenExisting, 0, 0);
  if (file == -1) {
    errno = GetLastError() == kNtErrorSharingViolation
      && path_has_ids(path, vendor, product) ? EBUSY : ENODEV;
    return -1;
  }
  rc = query_interface(h, file, vendor, product);
  CloseHandle(file);
  if (rc) {
    errno = ENODEV;
    return -1;
  }
  if (!(w = calloc(1, sizeof(*w)))) return -1;
  w->pid = getpid();
  // Not shared: every program that has it open gets each report, so two
  // agents would both answer.
  w->file = CreateFile(path, kNtGenericRead | kNtGenericWrite, 0, 0,
    kNtOpenExisting, kNtFileFlagOverlapped, 0);
  if (w->file == -1) {
    errno = GetLastError() == kNtErrorSharingViolation ? EBUSY
      : GetLastError() == kNtErrorAccessDenied ? EACCES : ENODEV;
    free(w);
    return -1;
  }
  // Reports wait here between reads. Fewer only means more sent again.
  hid.SetNumInputBuffers(w->file, HID_INPUT_BUFFERS);
  h->priv = w;
  h->fd = -1;
  if (start_read(h)) {
    CloseHandle(w->file);
    free(w);
    errno = EIO;
    return -1;
  }

  return 0;
}

static int find_and_open(struct hid *h, int vendor, int product)
{
  int rc = -1, error = ENODEV;
  char16_t *paths, *path;
  struct guid guid;
  uint32_t len;

  if (load_functions()) return -1;
  hid.GetHidGuid(&guid);
  if (get_interface_list_size(&len, &guid, 0, 0)
      || !(paths = calloc(len + 1, sizeof(*paths)))) {
    errno = ENODEV;
    return -1;
  }
  // It fails if a device has been plugged in since; the agent tries again.
  if (!get_interface_list(&guid, 0, paths, len, 0)) {
    for (path = paths; rc && *path; path += strlen16(path) + 1)
      // Of several interfaces, one may be in use or a keyboard's.
      if ((rc = open_path(h, path, vendor, product)) && errno != ENODEV) error = errno;
  }
  free(paths);
  if (rc) errno = error;

  return rc;
}

const struct hid_backend hid_backend_windows = {
  .open = find_and_open,
  .read = read_report,
  .write = write_report,
  .close = close_device,
};
#endif // __x86_64__: Cosmopolitan runs on Windows only on x86-64
