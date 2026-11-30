/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * A client's shared drives: folder names, free names and this server's mounts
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

#include <stdio.h>
#include <string.h>

#include "../drive/shadow_drive_names.h"

static int failures = 0;

static void expect_name(const char* what, const BYTE* data, size_t length, const char* dos,
                        const char* want)
{
	char dosName[8] = WINPR_C_ARRAY_INIT;
	if (dos)
		(void)strncpy(dosName, dos, sizeof(dosName));
	char got[SHADOW_DRIVE_NAME_MAX + 1] = WINPR_C_ARRAY_INIT;
	const size_t n = shadow_drive_name(data, length, dosName, got, sizeof(got));
	if ((n != strlen(want)) || (strcmp(got, want) != 0))
	{
		(void)fprintf(stderr, "FAIL name %s: '%s' (%zu), want '%s'\n", what, got, n, want);
		failures++;
	}
}

static void expect_text(const char* what, const char* text, const char* want)
{
	expect_name(what, (const BYTE*)text, strlen(text) + 1, "D", want);
}

/* taken: a list of names, NULL-terminated */
static BOOL in_list(const char* name, void* arg)
{
	for (const char* const* p = arg; *p; p++)
	{
		if (strcmp(*p, name) == 0)
			return TRUE;
	}
	return FALSE;
}

static BOOL all_taken(const char* name, void* arg)
{
	WINPR_UNUSED(name);
	WINPR_UNUSED(arg);
	return TRUE;
}

static void expect(const char* what, BOOL ok)
{
	if (!ok)
	{
		(void)fprintf(stderr, "FAIL %s\n", what);
		failures++;
	}
}

int TestShadowDriveNames(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	/* the full name: FreeRDP's client sends UTF-8 (its own '_' for ':' and the like) */
	expect_text("utf-8", "share", "share");
	expect_text("utf-8, not ascii", "f\xC3\xBCr_mich", "f\xC3\xBCr_mich");
	expect_text("a path", "a/b\\c", "a_b_c");
	expect_text("a control", "a\tb\x7F", "a_b_");
	expect_text("leading dots and spaces", " ..hidden", "hidden");
	expect_text("dot dot", "..", "drive");
	expect_text("trailing spaces", "C on PC  ", "C on PC");
	expect_text("bad utf-8", "a\xC3(b\xFF", "a_(b_");
	expect_text("overlong utf-8", "\xC0\xAF", "__");
	/* UTF-16LE, as mstsc may send it: "C on PC" and U+1F4BE (a surrogate pair) */
	{
		const BYTE u16[] = { 'C', 0, ' ', 0, 'o', 0, 'n', 0, ' ', 0, 'P', 0, 'C', 0, 0, 0 };
		expect_name("utf-16", u16, sizeof(u16), "C", "C on PC");
		const BYTE pair[] = { 'x', 0, 0x3D, 0xD8, 0xBE, 0xDC, 0, 0 };
		expect_name("utf-16 pair", pair, sizeof(pair), "X", "x\xF0\x9F\x92\xBE");
		const BYTE lone[] = { 'x', 0, 0x3D, 0xD8, 'y', 0, 0, 0 };
		expect_name("utf-16 lone surrogate", lone, sizeof(lone), "X", "x_y");
	}
	/* no device data: the DOS name, 8 bytes without a terminator */
	expect_name("dos name", nullptr, 0, "MYDRIVE1", "MYDRIVE1");
	expect_name("empty", (const BYTE*)"", 1, "", "drive");
	/* cut at a whole character */
	{
		char text[SHADOW_DRIVE_NAME_MAX + 8] = WINPR_C_ARRAY_INIT;
		memset(text, 'a', SHADOW_DRIVE_NAME_MAX - 1);
		/* "\xC3\xBC" would end one byte past the limit */
		(void)strcat(text, "\xC3\xBC");
		char want[SHADOW_DRIVE_NAME_MAX + 1] = WINPR_C_ARRAY_INIT;
		memset(want, 'a', SHADOW_DRIVE_NAME_MAX - 1);
		expect_text("cut", text, want);
	}
	{
		const char dos[8] = { 'X' };
		char small[8] = WINPR_C_ARRAY_INIT;
		expect("a buffer too small",
		       shadow_drive_name((const BYTE*)"x", 2, dos, small, sizeof(small)) == 0);
	}

	/* a free name */
	{
		const char* taken[] = { "share", "share-2", "share-3", nullptr };
		char out[SHADOW_DRIVE_NAME_MAX + 4] = WINPR_C_ARRAY_INIT;
		expect("free as it is", shadow_drive_unique("other", in_list, taken, out, sizeof(out)) &&
		                            (strcmp(out, "other") == 0));
		expect("free with -4", shadow_drive_unique("share", in_list, taken, out, sizeof(out)) &&
		                           (strcmp(out, "share-4") == 0));
		expect("none free", !shadow_drive_unique("share", all_taken, nullptr, out, sizeof(out)));
		char tiny[6] = WINPR_C_ARRAY_INIT;
		expect("too small for -2",
		       !shadow_drive_unique("share", in_list, taken, tiny, sizeof(tiny)));
	}

	/* mountinfo: an escaped mount point, optional fields, the source */
	{
		char mp[512] = WINPR_C_ARRAY_INIT;
		char type[64] = WINPR_C_ARRAY_INIT;
		char src[128] = WINPR_C_ARRAY_INIT;
		const char* line = "512 30 0:77 / /home/u/RemoteDrives/C\\040on\\040PC rw,nosuid,nodev "
		                   "shared:300 - fuse.freerdp-shadow freerdp-shadow:4242 "
		                   "rw,user_id=1000,group_id=1000\n";
		expect("mountinfo parses",
		       shadow_drive_mountinfo(line, mp, sizeof(mp), type, sizeof(type), src, sizeof(src)));
		expect("mountinfo mount point", strcmp(mp, "/home/u/RemoteDrives/C on PC") == 0);
		expect("mountinfo type", strcmp(type, "fuse.freerdp-shadow") == 0);
		expect("mountinfo source", strcmp(src, "freerdp-shadow:4242") == 0);
		UINT32 pid = 0;
		expect("ours, its pid", shadow_drive_mount_is_ours(type, src, &pid) && (pid == 4242));

		const char* none = "25 1 8:1 / / rw,relatime - ext4 /dev/sda1 rw\n";
		expect("no optional field",
		       shadow_drive_mountinfo(none, mp, sizeof(mp), type, sizeof(type), src, sizeof(src)) &&
		           (strcmp(mp, "/") == 0) && (strcmp(type, "ext4") == 0));
		expect("not ours: ext4", !shadow_drive_mount_is_ours(type, src, &pid));
		expect("not ours: another fuse", !shadow_drive_mount_is_ours("fuse.sshfs", "u@h:/", &pid));
		expect("not ours: a gvfs",
		       !shadow_drive_mount_is_ours("fuse.gvfsd-fuse", "gvfsd-fuse", &pid));
		expect("not ours: no pid", !shadow_drive_mount_is_ours("fuse", "freerdp-shadow:", &pid));
		expect("not ours: pid 0", !shadow_drive_mount_is_ours("fuse", "freerdp-shadow:0", &pid));
		expect("not ours: trailing text",
		       !shadow_drive_mount_is_ours("fuse", "freerdp-shadow:12x", &pid));
		expect("short line", !shadow_drive_mountinfo("1 2 3:4 /", mp, sizeof(mp), type,
		                                             sizeof(type), src, sizeof(src)));
		expect("no separator",
		       !shadow_drive_mountinfo("1 2 3:4 / /x rw shared:1 fuse src", mp, sizeof(mp), type,
		                               sizeof(type), src, sizeof(src)));
		char shortMp[4] = WINPR_C_ARRAY_INIT;
		expect("mount point too long", !shadow_drive_mountinfo(line, shortMp, sizeof(shortMp), type,
		                                                       sizeof(type), src, sizeof(src)));
	}

	if (failures == 0)
		(void)printf("TestShadowDriveNames: all passed\n");
	return (failures == 0) ? 0 : -1;
}
