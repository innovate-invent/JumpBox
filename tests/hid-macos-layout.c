/* hid-macos-layout.c - Compare link/hid-macos.h with Apple's headers
 *
 * Copyright 2026 The JumpBox authors
 *
 * Compiled on a Mac, and never run:
 *   cc -fsyntax-only -Ilink tests/hid-macos-layout.c
 */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDKeys.h>

#include "hid-macos.h"

#define SAME(expression, why) _Static_assert(expression, why)
// Whether a function has these arguments, which link/hid-macos.h declares by
// their sizes.
#define SAME_FUNCTION(name, result, ...) \
  SAME(__builtin_types_compatible_p(__typeof__(name), result(__VA_ARGS__)), #name)
#define SAME_NAME(ours, apples) SAME(!__builtin_strcmp(ours, apples), ours)

SAME(sizeof(io_service_t) == 4 && sizeof(IOReturn) == 4, "io_service_t, IOReturn");
SAME(sizeof(IOOptionBits) == 4 && sizeof(IOHIDReportType) == 4, "options, type");
SAME(sizeof(CFIndex) == sizeof(long) && sizeof(CFNumberType) == sizeof(long), "CFIndex");
SAME(sizeof(CFTimeInterval) == sizeof(double) && sizeof(Boolean) == 1, "double, Boolean");
SAME(sizeof(IOHIDDeviceRef) == sizeof(void *), "IOHIDDeviceRef");

SAME(__builtin_types_compatible_p(IOHIDCallback, void (*)(void *, IOReturn, void *)),
  "IOHIDCallback");
SAME(__builtin_types_compatible_p(IOHIDReportCallback, void (*)(void *, IOReturn,
  void *, IOHIDReportType, uint32_t, uint8_t *, CFIndex)), "IOHIDReportCallback");
SAME_FUNCTION(IOHIDDeviceCreate, IOHIDDeviceRef, CFAllocatorRef, io_service_t);
SAME_FUNCTION(IOHIDDeviceOpen, IOReturn, IOHIDDeviceRef, IOOptionBits);
SAME_FUNCTION(IOHIDDeviceClose, IOReturn, IOHIDDeviceRef, IOOptionBits);
SAME_FUNCTION(IOHIDDeviceSetProperty, Boolean, IOHIDDeviceRef, CFStringRef, CFTypeRef);
SAME_FUNCTION(IOHIDDeviceScheduleWithRunLoop, void, IOHIDDeviceRef, CFRunLoopRef,
  CFStringRef);
SAME_FUNCTION(IOHIDDeviceUnscheduleFromRunLoop, void, IOHIDDeviceRef, CFRunLoopRef,
  CFStringRef);
SAME_FUNCTION(IOHIDDeviceRegisterRemovalCallback, void, IOHIDDeviceRef,
  IOHIDCallback, void *);
SAME_FUNCTION(IOHIDDeviceRegisterInputReportCallback, void, IOHIDDeviceRef,
  uint8_t *, CFIndex, IOHIDReportCallback, void *);
SAME_FUNCTION(IOHIDDeviceSetReportWithCallback, IOReturn, IOHIDDeviceRef,
  IOHIDReportType, CFIndex, const uint8_t *, CFIndex, CFTimeInterval,
  IOHIDReportCallback, void *);

SAME_NAME(MACOS_HID_VENDOR_ID, kIOHIDVendorIDKey);
SAME_NAME(MACOS_HID_PRODUCT_ID, kIOHIDProductIDKey);
SAME_NAME(MACOS_HID_REPORT_DESCRIPTOR, kIOHIDReportDescriptorKey);
#ifdef kIOHIDMaxReportBufferCountKey
SAME_NAME(MACOS_HID_BUFFER_COUNT, kIOHIDMaxReportBufferCountKey);
#endif // kIOHIDMaxReportBufferCountKey: not in every SDK
SAME(MACOS_HID_SEIZE == kIOHIDOptionsTypeSeizeDevice, "kIOHIDOptionsTypeSeizeDevice");
SAME(MACOS_HID_OUTPUT == kIOHIDReportTypeOutput, "kIOHIDReportTypeOutput");
