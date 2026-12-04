/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The quality floor of the hardware video encoders, measured once at start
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

#include <freerdp/server/shadow.h>

/** The margin of the floor, in dB: FREERDP_SHADOW_QUALITY_FLOOR_DB (the environment or the
 *  configuration file), 1.0 by default */
#define SHADOW_QUALITY_FLOOR_DB_DEFAULT 1.0

/** Measure, once a process, every hardware encoder the order would pick against the software
 *  encoder of the same form at the same target bit rate, on the same desktop-like pictures; one
 *  whose RGB PSNR is under the software's less the margin is passed by for the form from then on
 *  (freerdp_encoder_floor_decline()). Every measurement is logged at INFO with its encode time.
 *  Runs in the abilities thread, before its first probe. */
FREERDP_LOCAL void shadow_encode_floor_measure(const rdpShadowServer* server);
