/* usb-windows.c - USB bulk channel on Windows, through WinUSB
 *
 * Copyright 2026 The JumpBox authors
 *
 * The device must have Windows' WinUSB driver, which its Microsoft OS
 * descriptors or an INF file ask for. WinUSB registers an interface for each
 * GUID in the device's DeviceInterfaceGUIDs in the registry:
 * https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/winusb-installation
 */
#ifdef __x86_64__
// Cosmopolitan's own functions, such as tprecode8to16(), need this before
// its headers.
#define _COSMO_SOURCE
#include <cosmo.h>
#include <errno.h>
#include <poll.h>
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
#include "libc/nt/enum/keyaccess.h"
#include "libc/nt/enum/reggetvalueflags.h"
#include "libc/nt/errors.h"
#include "libc/nt/registry.h"
#include "libc/nt/runtime.h"
#include "libc/nt/struct/overlapped.h"

#include "usb.h"

#define WINDOWS_API __attribute__((__ms_abi__))
// LoadLibraryEx(): only from System32, never from beside this program.
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x800
// OVERLAPPED's Internal while a transfer is on its way.
#define STATUS_PENDING 0x103
// Pipe policies, from winusbio.h.
#define SHORT_PACKET_TERMINATE 1
#define RAW_IO 7
// Longest registry key, device instance ID or interface name, with its NUL.
#define NAME_MAX16 512 /* UTF-16 units */
#define GUID_LENGTH 38 /* characters: {8-4-4-4-12} */
// How long closing waits for cancelled transfers.
#define CANCEL_WAIT 1000 /* ms */

// USB_INTERFACE_DESCRIPTOR and WINUSB_PIPE_INFORMATION, from usbspec.h and
// winusbio.h in the Windows SDK, and GUID.
struct usb_interface_descriptor {
  uint8_t bLength, bDescriptorType, bInterfaceNumber, bAlternateSetting,
    bNumEndpoints, bInterfaceClass, bInterfaceSubClass, bInterfaceProtocol,
    iInterface;
};
struct winusb_pipe_information {
  int32_t PipeType;
  uint8_t PipeId;
  uint16_t MaximumPacketSize;
  uint8_t Interval;
};
struct guid {
  uint32_t Data1;
  uint16_t Data2, Data3;
  uint8_t Data4[8];
};
_Static_assert(sizeof(struct NtOverlapped) <= sizeof(((struct usb_transfer *)0)->request), "it fits");

// Cosmopolitan imports none of these.
static struct {
  int32_t WINDOWS_API (*Initialize)(int64_t file, void **interface);
  int32_t WINDOWS_API (*Free)(void *interface);
  int32_t WINDOWS_API (*QueryInterfaceSettings)(void *interface, uint8_t alternate,
    struct usb_interface_descriptor *descriptor);
  int32_t WINDOWS_API (*QueryPipe)(void *interface, uint8_t alternate, uint8_t index,
    struct winusb_pipe_information *pipe);
  int32_t WINDOWS_API (*SetPipePolicy)(void *interface, uint8_t pipe, uint32_t policy,
    uint32_t length, const void *value);
  int32_t WINDOWS_API (*ReadPipe)(void *interface, uint8_t pipe, void *buf,
    uint32_t len, uint32_t *got, struct NtOverlapped *overlapped);
  int32_t WINDOWS_API (*WritePipe)(void *interface, uint8_t pipe, void *buf,
    uint32_t len, uint32_t *put, struct NtOverlapped *overlapped);
  int32_t WINDOWS_API (*GetOverlappedResult)(void *interface,
    struct NtOverlapped *overlapped, uint32_t *carried, int32_t wait);
  int32_t WINDOWS_API (*AbortPipe)(void *interface, uint8_t pipe);
} winusb;
// flags 0 is CM_GET_DEVICE_INTERFACE_LIST_PRESENT.
static uint32_t WINDOWS_API (*get_interface_list)(const struct guid *guid,
  const char16_t *instance, char16_t *list, uint32_t len, uint32_t flags);

struct usb_windows {
  int64_t file;
  void *interface;
  // The process that opened it, the only one that can use it.
  int pid;
};

static int load_functions(void)
{
  static const char *const names[] = {
    "WinUsb_Initialize", "WinUsb_Free", "WinUsb_QueryInterfaceSettings",
    "WinUsb_QueryPipe", "WinUsb_SetPipePolicy", "WinUsb_ReadPipe",
    "WinUsb_WritePipe", "WinUsb_GetOverlappedResult", "WinUsb_AbortPipe",
  };
  _Static_assert(sizeof(names) == sizeof(winusb), "one name for each member");
  int64_t dll, cfgmgr32;
  void *f;
  int i;

  if (get_interface_list) return 0;
  dll = LoadLibraryEx(u"winusb.dll", 0, LOAD_LIBRARY_SEARCH_SYSTEM32);
  cfgmgr32 = LoadLibraryEx(u"cfgmgr32.dll", 0, LOAD_LIBRARY_SEARCH_SYSTEM32);
  errno = ENOSYS;
  if (!dll || !cfgmgr32) return -1;
  for (i = 0; i < sizeof(names) / sizeof(*names); i++) {
    if (!(f = GetProcAddress(dll, names[i]))) return -1;
    memcpy((char *)&winusb + i * sizeof(f), &f, sizeof(f));
  }
  get_interface_list = GetProcAddress(cfgmgr32, "CM_Get_Device_Interface_ListW");

  return get_interface_list ? 0 : -1;
}

static int submit(struct usb *u, struct usb_transfer *t, size_t len)
{
  struct NtOverlapped *overlapped = (void *)&t->request;
  struct usb_windows *w = u->priv;

  *overlapped = (struct NtOverlapped){0};
  if (!(t->endpoint & USB_ENDPOINT_IN ? winusb.ReadPipe : winusb.WritePipe)(
      w->interface, t->endpoint, t->data, len, 0, overlapped)
      && GetLastError() != kNtErrorIoPending) {
    errno = EIO;
    return -1;
  }
  t->pending = 1;

  return 0;
}

// Take transfer t if it has finished.
static int reap_transfer(struct usb *u, struct usb_transfer *t)
{
  struct NtOverlapped *overlapped = (void *)&t->request;
  struct usb_windows *w = u->priv;
  uint32_t carried = 0;

  // As the SDK's HasOverlappedIoCompleted() does.
  if (!t->pending || *(volatile uintptr_t *)&overlapped->Internal == STATUS_PENDING)
    return 0;
  t->pending = 0;
  // Unplugged, or an endpoint the device has stopped.
  if (!winusb.GetOverlappedResult(w->interface, overlapped, &carried, 0)) {
    errno = EIO;
    return -1;
  }
  t->length = carried;

  return 1;
}

static int reap(struct usb *u)
{
  int i, rc, any = 0;

  for (i = 0; i < USB_READS + USB_WRITES; i++) {
    rc = reap_transfer(u, i < USB_READS ? &u->reads[i] : &u->writes[i - USB_READS]);
    if (rc < 0) return -1;
    any |= rc;
  }

  return any;
}

static int transfers_pending(struct usb *u)
{
  int i;

  reap(u);
  for (i = 0; i < USB_READS; i++) if (u->reads[i].pending) return 1;
  for (i = 0; i < USB_WRITES; i++) if (u->writes[i].pending) return 1;

  return 0;
}

static int close_device(struct usb *u)
{
  struct usb_windows *w = u->priv;
  int waited, pending;

  // A forked child has neither the handles nor the DLL's own memory.
  if (w->pid != getpid()) return -1;
  winusb.AbortPipe(w->interface, u->in);
  winusb.AbortPipe(w->interface, u->out);
  for (waited = 0; (pending = transfers_pending(u)) && waited < CANCEL_WAIT; waited++)
    poll(0, 0, 1);
  winusb.Free(w->interface);
  CloseHandle(w->file);
  if (pending) return -1;
  free(w);

  return 0;
}

// Take the interface's endpoints, if it is one to use. Returns 0 or -1.
static int query_endpoints(struct usb *u, void *interface)
{
  struct usb_interface_descriptor descriptor;
  struct winusb_pipe_information pipe;
  int i;

  if (!winusb.QueryInterfaceSettings(interface, 0, &descriptor)
      || descriptor.bInterfaceClass != USB_CLASS_VENDOR) return -1;
  u->in = u->out = 0;
  for (i = 0; i < descriptor.bNumEndpoints; i++) {
    if (!winusb.QueryPipe(interface, 0, i, &pipe)
        || pipe.PipeType != USB_ENDPOINT_BULK) continue;
    if (!(pipe.PipeId & USB_ENDPOINT_IN)) u->out = u->out ? : pipe.PipeId;
    else if (!u->in) {
      u->in = pipe.PipeId;
      u->in_size = pipe.MaximumPacketSize;
    }
  }

  return u->in && u->out && u->in_size ? 0 : -1;
}

// Open the interface that Windows calls path.
static int open_path(struct usb *u, const char16_t *path)
{
  struct usb_windows *w;
  uint8_t on = 1;

  if (!(w = calloc(1, sizeof(*w)))) return -1;
  w->pid = getpid();
  w->file = CreateFile(path, kNtGenericRead | kNtGenericWrite,
    kNtFileShareRead | kNtFileShareWrite, 0, kNtOpenExisting,
    kNtFileAttributeNormal | kNtFileFlagOverlapped, 0);
  if (w->file == -1) {
    // WinUSB lets one program at a time open a device.
    errno = GetLastError() == kNtErrorAccessDenied ? EBUSY : ENODEV;
    goto fail;
  }
  if (!winusb.Initialize(w->file, &w->interface)) {
    CloseHandle(w->file);
    errno = ENODEV;
    goto fail;
  }
  // RAW_IO passes every waiting read on to the device's controller, instead
  // of one at a time.
  if (query_endpoints(u, w->interface)
      || !winusb.SetPipePolicy(w->interface, u->in, RAW_IO, sizeof(on), &on)
      || !winusb.SetPipePolicy(w->interface, u->out, SHORT_PACKET_TERMINATE, sizeof(on), &on)) {
    winusb.Free(w->interface);
    CloseHandle(w->file);
    errno = ENODEV;
    goto fail;
  }
  u->priv = w;
  u->fd = -1;

  return 0;

fail:
  free(w);

  return -1;
}

static int parse_guid(const char16_t *text, struct guid *guid)
{
  char s[GUID_LENGTH + 1];
  uint8_t *d = guid->Data4;
  int i;

  for (i = 0; i < GUID_LENGTH && text[i] && text[i] < 128; i++) s[i] = text[i];
  s[i] = 0;

  return sscanf(s, "{%8x-%4hx-%4hx-%2hhx%2hhx-%2hhx%2hhx%2hhx%2hhx%2hhx%2hhx}",
    &guid->Data1, &guid->Data2, &guid->Data3, d, d + 1, d + 2, d + 3, d + 4,
    d + 5, d + 6, d + 7) == 11 ? 0 : -1;
}

// Open the device with this instance ID, whose registry key is instance.
static int open_instance(struct usb *u, int64_t instance, const char16_t *id)
{
  // A device has one or the other, a list or a single string.
  static const struct {
    const char16_t *name;
    int type;
  } values[] = {
    {u"DeviceInterfaceGUIDs", kNtRrfRtRegMultiSz},
    {u"DeviceInterfaceGUID", kNtRrfRtRegSz},
  };
  char16_t guids[NAME_MAX16], path[NAME_MAX16], *g;
  int i, error = ENODEV;
  struct guid guid;
  uint32_t len;

  for (i = 0; i < sizeof(values) / sizeof(*values); i++) {
    memset(guids, 0, sizeof(guids));
    len = sizeof(guids) - 2 * sizeof(*guids);
    if (RegGetValue(instance, u"Device Parameters", values[i].name, values[i].type,
        0, guids, &len)) continue;
    for (g = guids; *g; g += strlen16(g) + 1) {
      // An empty list when the device isn't plugged in: Windows keeps the
      // keys of every device ever seen.
      if (parse_guid(g, &guid) || get_interface_list(&guid, id, path, NAME_MAX16, 0)
          || !*path) continue;
      if (!open_path(u, path)) return 0;
      if (errno != ENODEV) error = errno;
    }
  }
  errno = error;

  return -1;
}

static int find_and_open(struct usb *u, int vendor, int product)
{
  char16_t name[NAME_MAX16], instance_name[NAME_MAX16], id[NAME_MAX16];
  char want[32], name8[NAME_MAX16], path[2 * NAME_MAX16];
  int i, j, rc = -1, error = ENODEV;
  int64_t usb, device, instance;
  uint32_t len;

  if (load_functions()) return -1;
  if (RegOpenKeyEx(kNtHkeyLocalMachine, u"SYSTEM\\CurrentControlSet\\Enum\\USB", 0,
      kNtKeyRead, &usb)) {
    errno = ENODEV;
    return -1;
  }
  // A device is VID_1209&PID_0001, and each function of one that has several
  // VID_1209&PID_0001&MI_01, with a driver of its own.
  snprintf(want, sizeof(want), "VID_%04X&PID_%04X", vendor, product);
  for (i = 0; rc && (len = NAME_MAX16, !RegEnumKeyEx(usb, i, name, &len, 0, 0, 0, 0)); i++) {
    tprecode16to8(name8, sizeof(name8), name);
    if (strncasecmp(name8, want, strlen(want))
        || (name8[strlen(want)] && name8[strlen(want)] != '&')) continue;
    if (RegOpenKeyEx(usb, name, 0, kNtKeyRead, &device)) continue;
    for (j = 0; rc && (len = NAME_MAX16, !RegEnumKeyEx(device, j, instance_name,
        &len, 0, 0, 0, 0)); j++) {
      if (RegOpenKeyEx(device, instance_name, 0, kNtKeyRead, &instance)) continue;
      len = snprintf(path, sizeof(path), "USB\\%s\\", name8);
      tprecode16to8(path + len, sizeof(path) - len, instance_name);
      tprecode8to16(id, NAME_MAX16, path);
      // Of several such devices, one may be in use or lack the interface.
      if ((rc = open_instance(u, instance, id)) && errno != ENODEV) error = errno;
      RegCloseKey(instance);
    }
    RegCloseKey(device);
  }
  RegCloseKey(usb);
  if (rc) errno = error;

  return rc;
}

const struct usb_backend usb_backend_windows = {
  .open = find_and_open,
  .submit = submit,
  .reap = reap,
  .close = close_device,
};
#endif // __x86_64__: Cosmopolitan runs on Windows only on x86-64
