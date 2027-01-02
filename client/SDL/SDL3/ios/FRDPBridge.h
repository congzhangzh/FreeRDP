/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * SDL client on iPhone and iPad: what the SwiftUI screens see of the client (Objective-C, imported
 * by Swift)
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

#pragma once

#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

/** The SwiftUI screens before a session (FRDPShellUI in FRDPShellUI.swift): found by name, so the
 *  Objective-C++ side needs no header generated from the Swift code. */
@protocol FRDPShellUIMaker <NSObject>
+ (UIViewController *)makeShellController;
/** The first connection to a server: its certificate's SHA-256, trust it or not. The answer is
 *  called once, on the main thread. */
+ (UIViewController *)makeCertificateController:(NSString *)server
                                         sha256:(NSString *)sha256
                                         answer:(void (^)(BOOL trust))answer
    NS_SWIFT_NAME(makeCertificateController(_:sha256:answer:));
@end

/** Posted each time the screens show again (after a session ended): reload, show the note */
extern NSNotificationName const FRDPShellShownNotification;

/** A saved connection as the desktop keeps it (rdp-kit-client profiles.json): its field names,
 *  text values ("true"/"false" for the switches). The password is never a field. */
typedef NSDictionary<NSString *, NSString *> FRDPFields;

/** What the screens ask of the client: the C++ model (sdl_shell_model) does the work. */
@interface FRDPShellBridge : NSObject
/** The saved connections, by name (case ignored); "name" is one of the fields */
+ (NSArray<FRDPFields *> *)connections NS_SWIFT_NAME(connections());
/** A new connection's fields: the defaults, nothing filled in */
+ (FRDPFields *)emptyConnection NS_SWIFT_NAME(emptyConnection());
/** Save under its name (or its host), replacing oldName when given: nil, or why not (an English
 *  word key: the screens show it in the user's language) */
+ (nullable NSString *)save:(FRDPFields *)fields replacing:(nullable NSString *)oldName NS_SWIFT_NAME(save(_:replacing:));
+ (void)remove:(NSArray<NSString *> *)names NS_SWIFT_NAME(remove(_:));
/** "<name> copy", "<name> copy 2", ...: a name no saved connection has */
+ (NSString *)copyNameOf:(NSString *)name NS_SWIFT_NAME(copyName(of:));
/** The name shown: the name, or the host */
+ (NSString *)titleOf:(FRDPFields *)fields NS_SWIFT_NAME(title(of:));

/** The codec list of the fields, in order: each row's "form" (its key), "name" and "on" */
+ (NSArray<FRDPFields *> *)codecRowsOf:(FRDPFields *)fields NS_SWIFT_NAME(codecRows(of:));
/** The phone's Default order */
+ (NSArray<FRDPFields *> *)defaultCodecRows NS_SWIFT_NAME(defaultCodecRows());
/** The fields' "gfx" and "gfx_order" for these rows */
+ (FRDPFields *)codecFieldsOf:(NSArray<FRDPFields *> *)rows NS_SWIFT_NAME(codecFields(of:));

/** Whether this build can send the phone's cameras to the remote desktop */
+ (BOOL)hasCamera NS_SWIFT_NAME(hasCamera());
/** The phone's cameras: each one's "id" (the field "camera_lens") and "name" (iOS's own), the one
 *  used without a choice first */
+ (NSArray<FRDPFields *> *)cameraLenses NS_SWIFT_NAME(cameraLenses());

/** The transport modes (their words: auto, quic, tcp+udp, tcp), and for each its name, its gray
 *  help line and why this build refuses it ("" when it does not), in the user's language */
+ (NSArray<NSString *> *)transportModes NS_SWIFT_NAME(transportModes());
+ (NSString *)transportName:(NSString *)mode NS_SWIFT_NAME(transportName(_:));
+ (NSString *)transportHelp:(NSString *)mode NS_SWIFT_NAME(transportHelp(_:));
+ (NSString *)transportRefusal:(NSString *)mode NS_SWIFT_NAME(transportRefusal(_:));
+ (NSArray<NSString *> *)logLevels NS_SWIFT_NAME(logLevels());

/** The system keyring's account of the connection (the desktop's:
 * rdp-kit-client/<user>@<host>:<port>, lowercase), or "" without a user or a host */
+ (NSString *)keyringServiceOf:(FRDPFields *)fields NS_SWIFT_NAME(keyringService(of:));

/** Start the session (the screens hide): nil, or why it cannot start (an English word key, or the
 *  transport's refusal, already in the user's language) */
+ (nullable NSString *)connect:(FRDPFields *)fields password:(NSString *)password NS_SWIFT_NAME(connect(_:password:));
/** The sessions that run, by name */
+ (NSArray<NSString *> *)running NS_SWIFT_NAME(running());
/** The one behind the list, "" for none */
+ (NSString *)back NS_SWIFT_NAME(back());
+ (void)goBack NS_SWIFT_NAME(goBack());
/** To a running session, or end it */
+ (void)goTo:(NSString *)name NS_SWIFT_NAME(go(to:));
+ (void)end:(NSString *)name NS_SWIFT_NAME(end(_:));
/** Why the last session ended, when it failed ("" when there is nothing to say); read once */
+ (NSString *)takeNote NS_SWIFT_NAME(takeNote());
@end

NS_ASSUME_NONNULL_END
