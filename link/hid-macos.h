/* hid-macos.h - The parts of Apple's interfaces that hid-macos.c uses
 *
 * Copyright 2026 The JumpBox authors
 *
 * Written from IOKit/hid's IOHIDBase.h, IOHIDDevice.h and IOHIDKeys.h, by the
 * rules in iokit.h.
 */
#ifndef JUMPBOX_HID_MACOS_H
#define JUMPBOX_HID_MACOS_H

#include <stdint.h>

// What the kernel lists for a HID device, and the setting for how many
// reports wait between reads.
#define MACOS_HID_VENDOR_ID "VendorID"
#define MACOS_HID_PRODUCT_ID "ProductID"
#define MACOS_HID_REPORT_DESCRIPTOR "ReportDescriptor"
#define MACOS_HID_BUFFER_COUNT "MaxReportBufferCount"
// kIOHIDOptionsTypeSeizeDevice, and kIOHIDReportTypeOutput.
#define MACOS_HID_SEIZE 1
#define MACOS_HID_OUTPUT 1

// IOHIDCallback and IOHIDReportCallback. A length is a CFIndex.
typedef void (*macos_hid_callback)(void *context, int32_t result, void *sender);
typedef void (*macos_hid_report_callback)(void *context, int32_t result,
  void *sender, uint32_t type, uint32_t id, uint8_t *report, long len);

// Functions named IOHIDDevice and the member's name.
struct macos_hid_functions {
  void *(*Create)(void *allocator, uint32_t service);
  int32_t (*Open)(void *device, uint32_t options);
  int32_t (*Close)(void *device, uint32_t options);
  uint8_t (*SetProperty)(void *device, void *key, void *value);
  void (*ScheduleWithRunLoop)(void *device, void *loop, void *mode);
  void (*UnscheduleFromRunLoop)(void *device, void *loop, void *mode);
  void (*RegisterRemovalCallback)(void *device, macos_hid_callback callback,
    void *context);
  void (*RegisterInputReportCallback)(void *device, uint8_t *report, long len,
    macos_hid_report_callback callback, void *context);
  int32_t (*SetReportWithCallback)(void *device, uint32_t type, long id,
    const uint8_t *report, long len, double timeout,
    macos_hid_report_callback callback, void *context);
};

#endif
