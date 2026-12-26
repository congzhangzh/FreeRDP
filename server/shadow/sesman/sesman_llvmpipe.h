/*
 * FreeRDP: A Remote Desktop Protocol Implementation
 * freerdp-shadow-sesman: a desktop without a graphics card
 *
 * Copyright 2026 Cong Zhang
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

#ifndef FREERDP_SERVER_SHADOW_SESMAN_LLVMPIPE_H
#define FREERDP_SERVER_SHADOW_SESMAN_LLVMPIPE_H

/* Without a graphics card Mesa's llvmpipe draws GNOME Shell, by default with a thread per CPU. The
 * last of these threads can still write to a fence (lp_fence) that the main thread has freed
 * already, into whatever has that memory by then, and GNOME Shell crashes much later. With
 * LP_NUM_THREADS=0 llvmpipe draws in the thread that asks, and there is no such thread. Only
 * llvmpipe reads the variable: with a graphics card it changes nothing.
 *
 * Shell text for the start of a headless session, run as its user before the desktop: sets it
 * unless the user has. Their value is in the environment already (PAM's: /etc/environment), in
 * ~/.config/environment.d, in their systemd manager's environment, or comes later from their login
 * shell, which gnome-session starts itself and which then wins. The files are read anew by the
 * program that reads them for the manager: a manager that outlives the desktop still has the value
 * of the last one, ours too. One line in the journal of the session's unit.
 * No braces around a variable: systemd-run would put its own value there, before the shell runs. */
#define SESMAN_LLVMPIPE_SHELL_FILES(files)                                                      \
	"lp=$(env | grep '^LP_NUM_THREADS=' || " files " 2>/dev/null | grep '^LP_NUM_THREADS=' || " \
	"systemctl --user show-environment 2>/dev/null | grep '^LP_NUM_THREADS='); "                \
	"if [ -n \"$lp\" ]; then export \"$lp\"; echo \"$lp is set already: left as it is\"; "      \
	"else export LP_NUM_THREADS=0; "                                                            \
	"echo 'without a graphics card the desktop is drawn in one thread (LP_NUM_THREADS=0)'; fi; "
#define SESMAN_LLVMPIPE_SHELL    \
	SESMAN_LLVMPIPE_SHELL_FILES( \
	    "/usr/lib/systemd/user-environment-generators/30-systemd-environment-d-generator")

#endif /* FREERDP_SERVER_SHADOW_SESMAN_LLVMPIPE_H */
