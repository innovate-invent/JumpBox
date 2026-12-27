/* usb-macos.h - The parts of Apple's interfaces that usb-macos.c uses
 *
 * Copyright 2026 The JumpBox authors
 *
 * Written from the headers named below, as an APE is compiled without Apple's
 * SDK. tests/usb-macos-layout.c compares them where there is one.
 *
 * Arguments narrower than 32 bits are declared as uint32_t: Apple's arm64
 * calling convention has the caller widen them, which the standard one, that
 * Cosmopolitan is compiled for, doesn't.
 */
#ifndef JUMPBOX_USB_MACOS_H
#define JUMPBOX_USB_MACOS_H

#include <stdint.h>

// IOReturn values, from IOKit/IOReturn.h.
#define MACOS_NOT_PRIVILEGED ((int32_t)0xe00002c1)
#define MACOS_EXCLUSIVE_ACCESS ((int32_t)0xe00002c5)
#define MACOS_NOT_PERMITTED ((int32_t)0xe00002e2)

// CoreFoundation's CFUUIDBytes, passed by value.
struct macos_uuid {
  uint8_t bytes[16];
};

// IOAsyncCallback1, from IOKit/IOKitLib.h. carried is a number of bytes.
typedef void (*macos_callback)(void *context, int32_t result, void *carried);

// IUNKNOWN_C_GUTS, from CoreFoundation/CFPlugInCOM.h, which starts each
// table of functions. An object is a pointer to a pointer to its table.
struct macos_plugin {
  void *reserved;
  int32_t (*QueryInterface)(void *self, struct macos_uuid id, void **object);
  uint32_t (*AddRef)(void *self);
  uint32_t (*Release)(void *self);
};

// IOUSBInterfaceInterface, the first version, which every later one starts
// with, from IOKit/usb/IOUSBLib.h. Functions not used here are only named.
struct macos_interface {
  struct macos_plugin plugin;
  int32_t (*CreateInterfaceAsyncEventSource)(void *self, void **source);
  void *GetInterfaceAsyncEventSource;
  void *CreateInterfaceAsyncPort;
  void *GetInterfaceAsyncPort;
  int32_t (*USBInterfaceOpen)(void *self);
  int32_t (*USBInterfaceClose)(void *self);
  int32_t (*GetInterfaceClass)(void *self, uint8_t *class);
  void *GetInterfaceSubClass;
  void *GetInterfaceProtocol;
  void *GetDeviceVendor;
  void *GetDeviceProduct;
  void *GetDeviceReleaseNumber;
  void *GetConfigurationValue;
  void *GetInterfaceNumber;
  void *GetAlternateSetting;
  int32_t (*GetNumEndpoints)(void *self, uint8_t *count);
  void *GetLocationID;
  void *GetDevice;
  void *SetAlternateInterface;
  void *GetBusFrameNumber;
  void *ControlRequest;
  void *ControlRequestAsync;
  // pipe counts from 1; direction is 1 for one to this system.
  int32_t (*GetPipeProperties)(void *self, uint32_t pipe, uint8_t *direction,
    uint8_t *number, uint8_t *type, uint16_t *packet_size, uint8_t *interval);
  void *GetPipeStatus;
  int32_t (*AbortPipe)(void *self, uint32_t pipe);
  void *ResetPipe;
  void *ClearPipeStall;
  void *ReadPipe;
  void *WritePipe;
  int32_t (*ReadPipeAsync)(void *self, uint32_t pipe, void *buf, uint32_t len,
    macos_callback callback, void *context);
  int32_t (*WritePipeAsync)(void *self, uint32_t pipe, void *buf, uint32_t len,
    macos_callback callback, void *context);
};

#endif
