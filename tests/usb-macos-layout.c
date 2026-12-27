/* usb-macos-layout.c - Compare link/usb-macos.h and iokit.h with Apple's headers
 *
 * Copyright 2026 The JumpBox authors
 *
 * Compiled on a Mac, and never run:
 *   cc -fsyntax-only -Ilink tests/usb-macos-layout.c
 */
#include <stddef.h>

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>

#include "iokit.h"
#include "usb-macos.h"

#define SAME(expression, why) _Static_assert(expression, why)
#define SAME_PLACE(member) \
  SAME(offsetof(struct macos_interface, member) \
    == offsetof(IOUSBInterfaceInterface, member), #member)

SAME(sizeof(struct macos_interface) <= sizeof(IOUSBInterfaceInterface), "size");
SAME(offsetof(struct macos_plugin, QueryInterface)
  == offsetof(IOCFPlugInInterface, QueryInterface), "QueryInterface");
SAME(offsetof(struct macos_plugin, Release)
  == offsetof(IOUSBInterfaceInterface, Release), "Release");
SAME_PLACE(CreateInterfaceAsyncEventSource);
SAME_PLACE(USBInterfaceOpen);
SAME_PLACE(USBInterfaceClose);
SAME_PLACE(GetInterfaceClass);
SAME_PLACE(GetNumEndpoints);
SAME_PLACE(GetPipeProperties);
SAME_PLACE(AbortPipe);
SAME_PLACE(ReadPipeAsync);
SAME_PLACE(WritePipeAsync);
SAME(sizeof(struct macos_uuid) == sizeof(CFUUIDBytes), "CFUUIDBytes");
SAME(sizeof(io_object_t) == 4 && sizeof(IOReturn) == 4, "io_object_t, IOReturn");
SAME(sizeof(CFNumberType) == sizeof(long), "CFNumberType");
SAME(sizeof(CFRunLoopRunResult) == 4, "CFRunLoopRunResult");

// The values that link/iokit.c and iokit.h have.
SAME(MACOS_NOT_PRIVILEGED == kIOReturnNotPrivileged, "kIOReturnNotPrivileged");
SAME(MACOS_EXCLUSIVE_ACCESS == kIOReturnExclusiveAccess, "kIOReturnExclusiveAccess");
SAME(MACOS_NOT_PERMITTED == kIOReturnNotPermitted, "kIOReturnNotPermitted");
SAME(kCFStringEncodingASCII == 0x0600, "kCFStringEncodingASCII");
SAME(CF_NUMBER_SINT32 == kCFNumberSInt32Type, "kCFNumberSInt32Type");
SAME((kIORegistryIterateRecursively | kIORegistryIterateParents) == 3, "search");
SAME(kCFRunLoopRunHandledSource == 4, "kCFRunLoopRunHandledSource");
SAME(kCFRunLoopRunTimedOut == 3, "kCFRunLoopRunTimedOut");
