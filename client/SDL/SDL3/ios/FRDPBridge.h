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
@end

NS_ASSUME_NONNULL_END
