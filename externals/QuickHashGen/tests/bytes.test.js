// QuickHashGen works on byte strings: one JS char (0-255) per byte of the C string,
// with text stored as UTF-8 the way a C compiler stores it.
const assert = require("assert");
const fs = require("fs");
const os = require("os");
const path = require("path");
const { execFileSync, spawnSync } = require("child_process");
const core = require("../QuickHashGenCore");

// utf8Encode
assert.strictEqual(core.utf8Encode("abc"), "abc");
assert.strictEqual(core.utf8Encode("caf\u00e9"), "caf\xc3\xa9");
assert.strictEqual(core.utf8Encode("\u65e5\u672c"), "\xe6\x97\xa5\xe6\x9c\xac");
assert.strictEqual(core.utf8Encode("\ud83d\ude00"), "\xf0\x9f\x98\x80");
assert.strictEqual(core.utf8Encode("\ud83d"), "\xef\xbf\xbd");

// parseCString: plain text as UTF-8, \u / \U as UTF-8, \x and octal as single bytes
assert.strictEqual(core.parseCString('"caf\u00e9"')[0], "caf\xc3\xa9");
assert.strictEqual(core.parseCString('"\\u00e9"')[0], "\xc3\xa9");
assert.strictEqual(core.parseCString('"\\U0001F600"')[0], "\xf0\x9f\x98\x80");
assert.strictEqual(core.parseCString('"\\xe9\\351\\0"')[0], "\xe9\xe9\0");
assert.strictEqual(core.parseCString('"\\x00000041"')[0], "A");
assert.throws(() => core.parseCString('"\\x100"'), /out of range/);
assert.throws(() => core.parseCString('"\\777"'), /out of range/);
assert.throws(() => core.parseCString('"\\ud800"'), /Illegal C escape sequence/);
assert.throws(() => core.parseCString('"\\U00110000"'), /Illegal C escape sequence/);

// escapeCString takes bytes only, and round-trips through parseCString
assert.throws(() => core.escapeCString("\u2414"), /byte string/);
for (const s of ["caf\xc3\xa9", "\xff0", "\x05" + "0018", "a\0" + "7", '\x80\xfe\t"\\']) {
	assert.strictEqual(core.parseCString(core.escapeCString(s))[0], s);
}
assert.strictEqual(core.escapeCString("caf\xc3\xa9"), '"caf\\xc3\\xa9"');

// escapeCString never writes "??", which starts a trigraph ("??!" is "|" where trigraphs are enabled)
assert.strictEqual(core.escapeCString("??!"), '"?\\?!"');
assert.strictEqual(core.escapeCString("a???b?c"), '"a?\\?\\?b?c"');
for (const s of ["??!", "???", "?", "!??", "??=??/??'??(??)??!??<??>??-"]) {
	const escaped = core.escapeCString(s);
	assert(!escaped.includes("??"), escaped);
	assert.strictEqual(core.parseCString(escaped)[0], s);
}

// plain input lines are UTF-8 too
assert.deepStrictEqual(core.parseQuickHashGenInput('caf\u00e9\n"\\xe9"\n'), ["caf\xc3\xa9", "\xe9"]);

// QuickHashGen rejects non-byte strings and zero bytes (strcmp/strncmp stop there)
assert.throws(() => new core.QuickHashGen(["\u2414", "a"], 2, 16, true, true, true, false, false, 1), /byte string/);
assert.throws(() => new core.QuickHashGen(["a\0b", "a\0c"], 2, 16, true, true, true, false, false, 1), /zero byte/);

// CLI: UTF-8 input becomes UTF-8 bytes in STRINGS, n bounds count bytes
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "qhg-"));
const cli = path.join(__dirname, "..", "QuickHashGenCLI.node.js");
function runCli(args, input) {
	return spawnSync("node", [cli].concat(args), { input: input, encoding: "utf8" });
}
try {
	const utf8 = runCli(["--seed", "3", "--tests", "500"], Buffer.from("\ufeffabc\ncaf\u00e9\n\u65e5\u672c\n", "utf8"));
	assert.strictEqual(utf8.status, 0, utf8.stderr);
	assert(utf8.stdout.includes('"abc", "caf\\xc3\\xa9", "\\xe6\\x97\\xa5\\xe6\\x9c\\xac"'), utf8.stdout);
	assert(utf8.stdout.includes("if (n < 3 || n > 6) return -1;"), utf8.stdout);

	const invalid = runCli(["--seed", "1"], Buffer.from([0x61, 0x0a, 0xe9, 0x0a]));
	assert.strictEqual(invalid.status, 1);
	assert(/not valid UTF-8/.test(invalid.stderr), invalid.stderr);

	const nul = runCli(["--seed", "1"], '"a\\0b"\n"c"\n');
	assert.strictEqual(nul.status, 1);
	assert(/zero byte/.test(nul.stderr), nul.stderr);

	// --eval-test used to read bytes >= 128 as negative and report a mismatch
	const high = path.join(tmp, "high.txt");
	fs.writeFileSync(high, '"\\xff\\xfe\\x80z"\n"\\xc3\\xa5y"\n"\\xe9\\x81\\x81x"\n"zz\\xf0\\x9f"\n');
	for (const seed of ["1", "2", "3"]) {
		const out = execFileSync("node", [cli, "--seed", seed, "--tests", "2000", "--eval-test", high], { encoding: "utf8" });
		const plain = execFileSync("node", [cli, "--seed", seed, "--tests", "2000", high], { encoding: "utf8" });
		assert.strictEqual(out, plain);
	}
} finally {
	fs.rmSync(tmp, { recursive: true, force: true });
}

console.log("byte string tests passed");
