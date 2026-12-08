// The page's pure functions, run outside a browser: node tests/share_js.cjs share/player.js
"use strict";
const path = require("path");
const p = require(path.resolve(process.argv[2]));
let fails = 0;
function eq(name, got, want) {
    if (got === want) return;
    fails++;
    console.error(`FAIL: ${name}: got ${JSON.stringify(got)}, want ${JSON.stringify(want)}`);
}
eq("clock 62.5", p.tbClock(62.5), "1:02");
eq("clock 3723", p.tbClock(3723), "1:02:03");
eq("clock 0", p.tbClock(0), "0:00");
eq("clock NaN", p.tbClock(NaN), "0:00");
const lines = [{ s: 0, e: 2 }, { s: 3, e: 5 }];
eq("active 1", p.tbActive(lines, 1), 0);
eq("active 2.5", p.tbActive(lines, 2.5), -1);
eq("active 4", p.tbActive(lines, 4), 1);
eq("active 9", p.tbActive(lines, 9), -1);
eq("active before", p.tbActive(lines, -1), -1);
eq("active none", p.tbActive([], 1), -1);
// a line without length lasts until the next one starts
const zero = [{ s: 0, e: 1 }, { s: 6, e: 6 }, { s: 7, e: 9 }];
eq("active zero-length", p.tbActive(zero, 6.5), 1);
eq("active zero-length next", p.tbActive(zero, 7.5), 2);
// voices that overlap: the most recent line still running wins, the longer one under it comes back
const over = [{ s: 0, e: 10 }, { s: 2, e: 4 }];
eq("overlap inside", p.tbActive(over, 3), 1);
eq("overlap after the short one", p.tbActive(over, 5), 0);
eq("overlap end", p.tbActive(over, 10.5), -1);
const same = [{ s: 1, e: 9 }, { s: 1, e: 2 }, { s: 12, e: 13 }];
eq("same start, short one over", p.tbActive(same, 3), 0);
eq("same start, both", p.tbActive(same, 1.5), 1);
eq("later line", p.tbActive(same, 12.5), 2);
const speakers = [{ name: "Alex" }, { name: "Sam" }];
eq("match accent", p.tbMatch({ k: 0, t: "Ça va" }, speakers, "ca"), true);
eq("match speaker", p.tbMatch({ k: 1, t: "hello" }, speakers, "sam"), true);
eq("match none", p.tbMatch({ k: 1, t: "hello" }, speakers, "bye"), false);
eq("match empty", p.tbMatch({ k: 9, t: "x" }, speakers, ""), true);
// the audio block: base64 back to the same bytes, across slices and with padding
const bytes = Buffer.alloc(300001);
for (let i = 0; i < bytes.length; i++) bytes[i] = (i * 7) & 255;
const back = p.tbDecode(bytes.toString("base64"));
eq("decode length", back.length, bytes.length);
eq("decode equal", Buffer.from(back).equals(bytes), true);
eq("decode spaces", Buffer.from(p.tbDecode(" Zm9v\nYmE= ")).toString(), "fooba");
eq("decode empty", p.tbDecode("").length, 0);
// a page's whole block, when a file is given (the long recording check in share.sh)
if (process.argv[3]) {
    const fs = require("fs");
    const page = fs.readFileSync(process.argv[3], "utf8");
    const m = page.match(/<script type="application\/octet-stream" id="tb-audio">([^<]*)<\/script>/);
    const raw = m ? p.tbDecode(m[1]) : new Uint8Array(0);
    eq("page audio decodes", raw.length > 0 && Buffer.from(raw).equals(Buffer.from(m[1], "base64")), true);
    eq("page audio is Ogg", Buffer.from(raw.subarray(0, 4)).toString("latin1"), "OggS");
    if (process.argv[4]) fs.writeFileSync(process.argv[4], raw);
}
if (fails) {
    console.error(`share_js: ${fails} FAILED`);
    process.exit(1);
}
console.log("share_js: all ok");
