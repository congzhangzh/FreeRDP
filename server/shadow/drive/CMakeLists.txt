# a client's shared drives in the session (MS-RDPEFS server side, Linux: ~/RemoteDrives/<name>, FUSE 3)
set(SHADOW_DRIVE_SRCS
    ${CMAKE_CURRENT_SOURCE_DIR}/shadow_drive.c ${CMAKE_CURRENT_SOURCE_DIR}/shadow_drive.h
    ${CMAKE_CURRENT_SOURCE_DIR}/shadow_drive_fuse.c ${CMAKE_CURRENT_SOURCE_DIR}/shadow_drive_fuse.h
    ${CMAKE_CURRENT_SOURCE_DIR}/shadow_drive_names.c ${CMAKE_CURRENT_SOURCE_DIR}/shadow_drive_names.h PARENT_SCOPE
)
