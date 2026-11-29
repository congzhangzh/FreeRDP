# a client's USB devices plugged into this host (MS-RDPEUSB server side, Linux: vhci-hcd)
set(SHADOW_USB_SRCS ${CMAKE_CURRENT_SOURCE_DIR}/shadow_usb.c ${CMAKE_CURRENT_SOURCE_DIR}/shadow_usb.h PARENT_SCOPE)
