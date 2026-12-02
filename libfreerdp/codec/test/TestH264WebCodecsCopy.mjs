/* Checks h264_wc_copy_rgb of h264_webcodecs.js in node: a browser's RGB of a BT.709 frame
 * (what Chrome on macOS returns for 10-bit HEVC 4:4:4, format null, colorSpace matrix
 * "bt709") must become BT.709 Y'CbCr again even for a 4:4:4 stream, and only a frame the
 * browser took for GBR (matrix "rgb") is copied as Cr, Y, Cb. The RGB below is Mac Chrome
 * 158's for a black, dark grey and white test card (BT.709 full range VUI, as our servers
 * write it). Usage: node TestH264WebCodecsCopy.mjs <h264_webcodecs.js> */
import { readFileSync } from "node:fs";
import vm from "node:vm";

const lib = {};
const ctx = { addToLibrary: (o) => Object.assign(lib, o), HEAPU8: new Uint8Array(4096), Module: {},
	          console };
vm.runInNewContext(readFileSync(process.argv[2], "utf-8"), ctx);
const copy = lib.$h264_wc_copy_rgb;

function frame(rgb, matrix)
{
	return {
		visibleRect: { width: rgb.length, height: 1 },
		colorSpace: { matrix, fullRange: false },
		allocationSize: () => 4 * rgb.length,
		copyTo: (dst) => {
			rgb.forEach((p, i) => dst.set([ ...p, 255 ], 4 * i));
			return Promise.resolve([ { offset: 0, stride: 4 * rgb.length } ]);
		}
	};
}

const rgb = [ [ 0, 0, 0 ], [ 38, 40, 38 ], [ 253, 255, 253 ] ];
const t = { y: 0, u: 64, v: 128, ys: 64, cs: 64, gbr: 1 };
let failed = 0;
async function check(name, matrix, gbr, want)
{
	ctx.HEAPU8.fill(0);
	await copy(frame(rgb, matrix), { ...t, gbr }, [ 0, 1, 2 ]);
	const h = ctx.HEAPU8;
	rgb.forEach((_, i) => {
		const got = [ h[t.y + i], h[t.u + i], h[t.v + i] ];
		const ok = got.every((v, k) => Math.abs(v - want[i][k]) <= 2);
		if (!ok)
			failed++;
		console.log(`${ok ? "ok  " : "FAIL"} ${name} pixel ${i}: Y'CbCr ${got} want ${want[i]}`);
	});
}
/* grey stays grey: Cb = Cr = 128 */
await check("4:4:4, bt709", "bt709", 1, [ [ 0, 128, 128 ], [ 39, 128, 128 ], [ 254, 128, 128 ] ]);
await check("4:4:4, no matrix", null, 0, [ [ 0, 128, 128 ], [ 39, 128, 128 ], [ 254, 128, 128 ] ]);
/* GBR: green is Y, blue Cb, red Cr */
await check("GBR", "rgb", 0, [ [ 0, 0, 0 ], [ 40, 38, 38 ], [ 255, 253, 253 ] ]);
process.exit(failed ? 1 : 0);
