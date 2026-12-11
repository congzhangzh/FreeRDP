/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * USB Devices Virtual Channel Extension [MS-RDPEUSB], server side
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef FREERDP_CHANNEL_URBDRC_SERVER_URBDRC_H
#define FREERDP_CHANNEL_URBDRC_SERVER_URBDRC_H

#include <winpr/stream.h>

#include <freerdp/api.h>
#include <freerdp/types.h>
#include <freerdp/freerdp.h>

#ifdef __cplusplus
extern "C"
{
#endif

	/** @file
	 * The server role of MS-RDPEUSB: a client's redirected USB devices, one URBDRC dynamic channel
	 * each beside the control channel.
	 *
	 * The server opens the control channel and asks for the capabilities; the client answers and
	 * announces its devices (ADD_VIRTUAL_CHANNEL); for each one the server opens one more URBDRC
	 * channel, on which the client sends ADD_DEVICE. DeviceAdded decides: refused, the device's
	 * channel is closed and the client lets the device go. Admitted, the server sends the device
	 * TS_URB requests (urbdrc_server_transfer, built with the urbdrc_server_write_* helpers) and
	 * gets each one's completion back by its RequestId.
	 *
	 * Threads: one thread drives a context: it waits on urbdrc_server_get_event_handles and calls
	 * urbdrc_server_check_events, which runs the callbacks. While a channel is still being opened
	 * the handles do not signal its opening: wait with a timeout (100 ms) while
	 * urbdrc_server_is_pending says so.
	 */

	typedef struct s_urbdrc_server_context UrbdrcServerContext;

	/** A device as the client's ADD_DEVICE describes it ([MS-RDPEUSB] 2.2.4.2) */
	typedef struct
	{
		UINT32 UsbDevice; /** the client's id of the device (InterfaceId of its requests) */
		UINT16 VendorId;  /** from the first hardware id, USB\\VID_xxxx&PID_xxxx[&REV_xxxx] */
		UINT16 ProductId;
		UINT16 Revision; /** 0 when the hardware id has no REV_ */
		BOOL HasClass;   /** the compatibility ids name a class (USB\\Class_xx...) */
		BYTE DeviceClass;
		BYTE DeviceSubClass;
		BYTE DeviceProtocol;
		BOOL Composite;             /** USB\\COMPOSITE among the compatibility ids */
		UINT32 SupportedUsbVersion; /** USB_DEVICE_CAPABILITIES.Supported_USB_Version (bcdUSB) */
		BOOL HighSpeed;             /** USB_DEVICE_CAPABILITIES.DeviceIsHighSpeed */
		const char* InstanceId;     /** UTF-8 */
		const char* HardwareIds;    /** UTF-8 strings, each ended by a NUL, the list by a second */
		const char* CompatibilityIds; /** the same */
		const char* ContainerId;
	} URBDRC_SERVER_DEVICE;

	/** A completion of a request: IOCONTROL_COMPLETION, URB_COMPLETION or URB_COMPLETION_NO_DATA */
	typedef struct
	{
		UINT32 FunctionId; /** IOCONTROL_COMPLETION 0x100, URB_COMPLETION 0x101, _NO_DATA 0x102 */
		UINT32 RequestId;
		INT32 HResult;
		UINT32 UsbdStatus; /** TS_URB_RESULT_HEADER.UsbdStatus; 0 for IOCONTROL */
		const BYTE*
		    TsUrbResult; /** the whole TS_URB_RESULT (its header first); nullptr for IOCONTROL */
		UINT32 CbTsUrbResult;
		UINT32 OutputBufferSize;  /** bytes transferred (IN: in OutputBuffer; OUT: written) */
		const BYTE* OutputBuffer; /** URB_COMPLETION and IOCONTROL_COMPLETION only, else nullptr */
	} URBDRC_SERVER_COMPLETION;

	typedef BOOL (*psUrbdrcServerDeviceAdded)(UrbdrcServerContext* context,
	                                          const URBDRC_SERVER_DEVICE* device);
	typedef void (*psUrbdrcServerDeviceRemoved)(UrbdrcServerContext* context, UINT32 UsbDevice);
	typedef void (*psUrbdrcServerCompletion)(UrbdrcServerContext* context, UINT32 UsbDevice,
	                                         const URBDRC_SERVER_COMPLETION* completion);

	struct s_urbdrc_server_context
	{
		HANDLE vcm;
		void* custom; /** the application's */

		/** A device was announced: TRUE takes it, FALSE closes its channel (refused) */
		psUrbdrcServerDeviceAdded DeviceAdded;
		/** The device's channel closed (unplugged at the client, refused, or closed here) */
		psUrbdrcServerDeviceRemoved DeviceRemoved;
		/** A request's completion */
		psUrbdrcServerCompletion Completion;
	};

	/** TS_URB functions the helpers write ([MS-RDPEUSB] 2.2.9.1.4) */
#define URBDRC_TS_URB_SELECT_CONFIGURATION 0x0000
#define URBDRC_TS_URB_SELECT_INTERFACE 0x0001
#define URBDRC_TS_URB_BULK_OR_INTERRUPT_TRANSFER 0x0009
#define URBDRC_TS_URB_SYNC_RESET_PIPE_AND_CLEAR_STALL 0x001E
#define URBDRC_TS_URB_CONTROL_TRANSFER_EX 0x0032

/** USBD_STATUS values a completion may carry ([MS-RDPEUSB] 2.2.9.1.2 / usb.h) */
#define URBDRC_USBD_STATUS_SUCCESS 0x00000000
#define URBDRC_USBD_STATUS_STALL_PID 0xC0000004
#define URBDRC_USBD_STATUS_CANCELED 0xC0010000

/** TransferFlags */
#define URBDRC_USBD_TRANSFER_DIRECTION_IN 0x00000001
#define URBDRC_USBD_SHORT_TRANSFER_OK 0x00000002
#define URBDRC_USBD_DEFAULT_PIPE_TRANSFER 0x00000008

/** UsbRetractReason_BlockedByPolicy */
#define URBDRC_RETRACT_BLOCKED_BY_POLICY 0x00000001

	FREERDP_API void urbdrc_server_context_free(UrbdrcServerContext* context);

	WINPR_ATTR_MALLOC(urbdrc_server_context_free, 1)
	FREERDP_API UrbdrcServerContext* urbdrc_server_context_new(HANDLE vcm);

	/** Opens the control channel; the capability request goes once the client has opened it */
	FREERDP_API UINT urbdrc_server_open(UrbdrcServerContext* context);

	/** Closes every channel: the client lets its devices go. DeviceRemoved runs for each one */
	FREERDP_API UINT urbdrc_server_close(UrbdrcServerContext* context);

	/** The channels' event handles, for WaitForMultipleObjects
	 *  @return how many were written to handles (at most count) */
	FREERDP_API DWORD urbdrc_server_get_event_handles(UrbdrcServerContext* context, HANDLE* handles,
	                                                  DWORD count);

	/** TRUE while a channel waits for the client to open it: poll with a timeout */
	FREERDP_API BOOL urbdrc_server_is_pending(UrbdrcServerContext* context);

	/** Reads what every channel has, opens what the client asked for, runs the callbacks
	 *  @return CHANNEL_RC_OK, or an error when the control channel is gone */
	FREERDP_API UINT urbdrc_server_check_events(UrbdrcServerContext* context);

	/** Sends TRANSFER_IN_REQUEST (in) or TRANSFER_OUT_REQUEST: tsUrb holds a whole TS_URB (from
	 *  the urbdrc_server_write_* helpers, its length the stream's position), then
	 *  OutputBufferSize and, for OUT, that many bytes of outData */
	FREERDP_API UINT urbdrc_server_transfer(UrbdrcServerContext* context, UINT32 UsbDevice, BOOL in,
	                                        wStream* tsUrb, UINT32 OutputBufferSize,
	                                        const BYTE* outData);

	/** CANCEL_REQUEST for a pending request: its completion may still come */
	FREERDP_API UINT urbdrc_server_cancel(UrbdrcServerContext* context, UINT32 UsbDevice,
	                                      UINT32 RequestId);

	/** RETRACT_DEVICE, then the device's channel is closed */
	FREERDP_API UINT urbdrc_server_retract(UrbdrcServerContext* context, UINT32 UsbDevice,
	                                       UINT32 Reason);

	/** TS_URB_CONTROL_TRANSFER_EX on the default pipe with this setup packet */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL urbdrc_server_write_control_transfer(wStream* s, UINT32 RequestId,
	                                                      UINT32 TransferFlags, UINT32 Timeout,
	                                                      const BYTE setup[8]);

	/** TS_URB_BULK_OR_INTERRUPT_TRANSFER on a pipe */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL urbdrc_server_write_bulk_or_interrupt(wStream* s, UINT32 RequestId,
	                                                       UINT32 PipeHandle, UINT32 TransferFlags);

	/** TS_URB_SELECT_CONFIGURATION for a whole configuration descriptor (as the device returns
	 *  it): every interface in its first alternate setting, every pipe it has */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL urbdrc_server_write_select_configuration(wStream* s, UINT32 RequestId,
	                                                          const BYTE* config, size_t length);

	/** TS_URB_SELECT_INTERFACE: one interface's alternate setting from the configuration */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL urbdrc_server_write_select_interface(wStream* s, UINT32 RequestId,
	                                                      UINT32 ConfigurationHandle,
	                                                      const BYTE* config, size_t length,
	                                                      BYTE InterfaceNumber,
	                                                      BYTE AlternateSetting);

	/** A TS_URB_PIPE_REQUEST (e.g. URBDRC_TS_URB_SYNC_RESET_PIPE_AND_CLEAR_STALL) */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL urbdrc_server_write_pipe_request(wStream* s, UINT32 RequestId, UINT16 Function,
	                                                  UINT32 PipeHandle);

	/** The pipe handles a TS_URB_SELECT_CONFIGURATION_RESULT or _SELECT_INTERFACE_RESULT gives:
	 *  pipeHandles[urbdrc_server_endpoint_index(address)] = handle; others are left alone
	 *  @param ConfigurationHandle set from a configuration result, may be nullptr */
	WINPR_ATTR_NODISCARD
	FREERDP_API BOOL urbdrc_server_read_pipe_handles(const BYTE* tsUrbResult, UINT32 cbTsUrbResult,
	                                                 BOOL configuration,
	                                                 UINT32* ConfigurationHandle,
	                                                 UINT32 pipeHandles[32]);

	/** 0..15 for OUT endpoints, 16..31 for IN */
	static inline size_t urbdrc_server_endpoint_index(BYTE address)
	{
		return (address & 0x0F) | ((address & 0x80) ? 16 : 0);
	}

#ifdef __cplusplus
}
#endif

#endif /* FREERDP_CHANNEL_URBDRC_SERVER_URBDRC_H */
