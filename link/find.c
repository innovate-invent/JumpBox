/* find.c - Find channels a machine offers
 *
 * Copyright 2026 The JumpBox authors
 */
#include <cosmo.h>
#include <errno.h>
#include <glob.h>
#include <limits.h>
#include <mntent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "libc/nt/dll.h"
#include "libc/nt/enum/keyaccess.h"
#include "libc/nt/enum/reggetvalueflags.h"
#include "libc/nt/files.h"
#include "libc/nt/registry.h"
#include "libc/nt/runtime.h"

#include "channel.h"

// Longest registry key or COM port name, with its NUL.
#define NAME_MAX16 256 /* UTF-16 units */

// Where USB serial ports appear, by system. USB devices only: opening a port
// raises DTR, which built-in ports may have wired to anything.
static const char *const serial_patterns[] = {
  "/dev/ttyACM*", "/dev/ttyUSB*",                // Linux
  "/dev/cu.usb*",                                // macOS's own drivers
  "/dev/cu.SLAB_USB*", "/dev/cu.wchusbserial*",  // macOS, vendors' drivers
  "/dev/cuaU[0-9]", "/dev/cuaU[0-9][0-9]",       // FreeBSD and OpenBSD
  "/dev/dtyU[0-9]", "/dev/dtyU[0-9][0-9]",       // NetBSD
};

// Filesystems on a network, where looking for a file may hang.
static const char *const network_types[] = {
  "nfs", "cifs", "smb", "afp", "webdav", "9p", "ceph", "afs", "fuse.sshfs",
  "autofs",
};

// Call found if dir holds both files.
static void files_find_in(const char *dir, void (*found)(const char *read_path,
  const char *write_path, void *arg), void *arg)
{
  char read_path[PATH_MAX], write_path[PATH_MAX];
  const char *slash = *dir && dir[strlen(dir) - 1] == '/' ? "" : "/";
  struct stat st;

  if (snprintf(read_path, sizeof(read_path), "%s%s" CHANNEL_FILES_TO_AGENT,
      dir, slash) >= sizeof(read_path)
    || snprintf(write_path, sizeof(write_path), "%s%s" CHANNEL_FILES_FROM_AGENT,
      dir, slash) >= sizeof(write_path)) return;
  if (!stat(read_path, &st) && S_ISREG(st.st_mode)
      && !stat(write_path, &st) && S_ISREG(st.st_mode))
    found(read_path, write_path, arg);
}

#ifdef __x86_64__
// GetDriveType(), which isn't among Cosmopolitan's imports, and its result for
// a network drive.
typedef uint32_t __attribute__((__ms_abi__)) (*get_drive_type_fn)(const char16_t *);
#define DRIVE_REMOTE 4

// Buses whose devices have serial ports, by their names in the registry under
// HKLM\SYSTEM\CurrentControlSet\Enum. FTDI's driver puts its ports on a bus of its own.
static const char16_t *const usb_buses[] = {u"USB", u"FTDIBUS"};

// Whether a device now attached has the COM port name: Windows lists those in
// SERIALCOMM, and keeps every device ever seen under Enum.
static int port_attached(const char16_t *port)
{
  char16_t value[NAME_MAX16], data[NAME_MAX16];
  uint32_t value_len, data_len;
  int64_t key;
  int i, found = 0;

  if (RegOpenKeyEx(kNtHkeyLocalMachine, u"HARDWARE\\DEVICEMAP\\SERIALCOMM", 0,
      kNtKeyRead, &key)) return 0;
  for (i = 0; !found; i++) {
    value_len = NAME_MAX16;
    data_len = sizeof(data) - sizeof(*data);
    memset(data, 0, sizeof(data));
    if (RegEnumValue(key, i, value, &value_len, 0, 0, (unsigned char *)data, &data_len)) break;
    found = !strcmp16(data, port);
  }
  RegCloseKey(key);

  return found;
}

static int serial_find_windows(void (*found)(const char *path, void *arg), void *arg)
{
  char16_t name[NAME_MAX16], port[NAME_MAX16];
  char path[NAME_MAX16];
  uint32_t len;
  int64_t key, bus, device, instance;
  int b, i, j;

  if (RegOpenKeyEx(kNtHkeyLocalMachine, u"SYSTEM\\CurrentControlSet\\Enum", 0,
      kNtKeyRead, &key)) {
    errno = EACCES;
    return -1;
  }
  for (b = 0; b < sizeof(usb_buses) / sizeof(*usb_buses); b++) {
    // No device of this bus was ever attached.
    if (RegOpenKeyEx(key, usb_buses[b], 0, kNtKeyRead, &bus)) continue;
    for (i = 0; len = NAME_MAX16, !RegEnumKeyEx(bus, i, name, &len, 0, 0, 0, 0); i++) {
      if (RegOpenKeyEx(bus, name, 0, kNtKeyRead, &device)) continue;
      for (j = 0; len = NAME_MAX16, !RegEnumKeyEx(device, j, name, &len, 0, 0, 0, 0); j++) {
        if (RegOpenKeyEx(device, name, 0, kNtKeyRead, &instance)) continue;
        len = sizeof(port);
        // Only ports have a PortName; printers' (LPT1) isn't in SERIALCOMM.
        if (!RegGetValue(instance, u"Device Parameters", u"PortName",
            kNtRrfRtRegSz, 0, port, &len) && port_attached(port)) {
          tprecode16to8(path, sizeof(path), port);
          found(path, arg);
        }
        RegCloseKey(instance);
      }
      RegCloseKey(device);
    }
    RegCloseKey(bus);
  }
  RegCloseKey(key);

  return 0;
}

static void files_find_windows(void (*found)(const char *read_path,
  const char *write_path, void *arg), void *arg)
{
  get_drive_type_fn get_drive_type = (get_drive_type_fn)GetProcAddress(
    GetModuleHandle("kernel32.dll"), "GetDriveTypeW");
  uint32_t drives = GetLogicalDrives();
  char16_t root[] = u"A:\\";
  char dir[] = "/a";
  int i;

  for (i = 0; i < 26; i++) {
    root[0] = u'A' + i;
    dir[1] = 'a' + i;
    // Looking on a network drive whose server is gone would hang.
    if (drives >> i & 1 && get_drive_type && get_drive_type(root) != DRIVE_REMOTE)
      files_find_in(dir, found, arg);
  }
}
#endif // __x86_64__

int channel_serial_find(void (*found)(const char *path, void *arg), void *arg)
{
  glob_t g;
  size_t i, j;

#ifdef __x86_64__
  if (IsWindows()) return serial_find_windows(found, arg);
#endif // __x86_64__
  for (i = 0; i < sizeof(serial_patterns) / sizeof(*serial_patterns); i++) {
    if (glob(serial_patterns[i], 0, 0, &g)) continue;
    for (j = 0; j < g.gl_pathc; j++) found(g.gl_pathv[j], arg);
    globfree(&g);
  }

  return 0;
}

void channel_files_find(const char *dir, void (*found)(const char *read_path,
  const char *write_path, void *arg), void *arg)
{
  struct mntent *m;
  FILE *mounts;
  int i;

  files_find_in(dir, found, arg);
#ifdef __x86_64__
  if (IsWindows()) {
    files_find_windows(found, arg);
    return;
  }
#endif // __x86_64__
  // Cosmopolitan makes up this table on systems without one.
  if (!(mounts = setmntent("/proc/mounts", "r"))) return;
  while ((m = getmntent(mounts))) {
    for (i = 0; i < sizeof(network_types) / sizeof(*network_types); i++)
      if (!strncmp(m->mnt_type, network_types[i], strlen(network_types[i]))) break;
    if (i == sizeof(network_types) / sizeof(*network_types))
      files_find_in(m->mnt_dir, found, arg);
  }
  endmntent(mounts);
}
