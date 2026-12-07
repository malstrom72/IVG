const assert = require("assert");
const fs = require("fs");
const path = require("path");
const core = require("../QuickHashGenCore");

// computeTableBounds / iterationsFor
{
	const strings = ["a", "b", "c"]; // length 3 -> nextPow2 = 4, max = 32
	const { minSize, maxSize } = core.computeTableBounds(strings);
	assert.strictEqual(minSize, 4);
	assert.strictEqual(maxSize, 32);
	assert.strictEqual(core.iterationsFor(strings.length, 200), Math.max(1, Math.floor(200 / 3)));
}

// seed helpers
{
	const txt = "/* Built with QuickHashGen */\n// Seed: 123\nint x;\n";
	assert.strictEqual(core.parseSeedComment(txt), 123);
	assert.strictEqual(core.formatSeedComment(456), "// Seed: 456");
}

// bracket/initializer helpers
{
	const code = "static const int HASH_TABLE[4] = { 1, 2, { 3, 4 }, 5 };";
	const ds = code.indexOf("HASH_TABLE[");
	const rng = core.findInitializerRange(code, ds);
	assert(rng && code[rng.open] === "{" && code[rng.close] === "}");
	const line = "int stringIndex = HASH_TABLE[(a[b[2]] & 31) ^ 7];";
	const open = line.indexOf("[");
	const close = core.findMatchingSquare(line, open);
	assert.strictEqual(close, line.lastIndexOf("]") - 0);
}

// updateCCodeWithSolution round-trip
{
	const inputPath = path.join(__dirname, "input1.txt");
	const strings = core.parseQuickHashGenInput(fs.readFileSync(inputPath, "utf8"));
	const { minSize, maxSize } = core.computeTableBounds(strings);
	const seed = 1;
	const qh = new core.QuickHashGen(strings, minSize, maxSize, true, true, true, false, false, seed);
	const rng = new core.XorshiftPRNG2x32(seed);
	let best = null;
	const tests = 1000;
	while (qh.getTestedCount() < tests) {
		const found = core.scheduleStep(qh, best, rng, strings.length, tests - qh.getTestedCount());
		if (found && (best === null || found.cost < best.cost || (found.cost === best.cost && found.table.length < best.table.length))) {
			best = found;
			if (best.complexity === 1) break;
		}
	}
	assert(best, "no solution found for helper round-trip test");
	const tpl = core.makeCTemplate({
		zeroTerminated: true,
		functionName: "lookup",
		header: "/* Built with QuickHashGen CLI */\n",
		includeSeedComment: true,
		includeAssert: false,
	});
	const full = qh.generateCOutput(tpl, best);
	const patched = core.updateCCodeWithSolution(full, qh, best, {
		zeroTerminated: true,
		functionName: "lookup",
		header: "/* Built with QuickHashGen CLI */\n",
		includeSeedComment: true,
		includeAssert: false,
	});
	assert.strictEqual(patched, full);
}

console.log("helpers tests passed");

// updateCCodeMetadata should update STRINGS size and n-guard
{
	const code0 =
		"/* Built with QuickHashGen */\n" +
		"// Seed: 1\n" +
		"static int lookup(int n, const char* s /* string (zero terminated) */) {\n" +
		'\tstatic const char* STRINGS[2] = { "a", "bbb" };\n' +
		"\tstatic const int HASH_TABLE[4] = { 0, 1, 2, 3 };\n" +
		"\tconst unsigned char* p = (const unsigned char*) s;\n" +
		"\tif (n < 0 || n > 0) return -1;\n" +
		"\tint stringIndex = HASH_TABLE[(n + p[0]) & 3];\n" +
		"\treturn (stringIndex >= 0 && strcmp(s, STRINGS[stringIndex]) == 0) ? stringIndex : -1;\n" +
		"}\n";
	const strings2 = ["a", "bbb", "cc"]; // minLen=1, maxLen=3, count=3
	const updated = core.updateCCodeMetadata(code0, strings2);
	// STRINGS size updated
	assert(updated.includes("STRINGS[3]"));
	// Guard updated to new min/max
	assert(updated.includes("if (n < 1 || n > 3)"));
}

// updateCCodeWithSolution must not patch code that lacks a HASH_TABLE declaration
// (it used to write the table numbers into the STRINGS initializer)
{
	const strings = ["aa", "bb", "cc"];
	const qh = new core.QuickHashGen(strings, 4, 32, true, true, true, false, false, 5);
	const rng = new core.XorshiftPRNG2x32(5);
	let best = null;
	while (qh.getTestedCount() < 500) {
		const found = core.scheduleStep(qh, best, rng, strings.length, 500 - qh.getTestedCount());
		if (found && (best === null || found.cost < best.cost)) best = found;
	}
	const opts = { zeroTerminated: true, functionName: "lookup", header: "/* Built with QuickHashGen */\n", includeSeedComment: true };
	const full = qh.generateCOutput(core.makeCTemplate(opts), best);
	const onlyStrings = 'static const char* STRINGS[3] = { "aa", "bb", "cc" };\nint x = 5;\n';
	assert.strictEqual(core.updateCCodeWithSolution(onlyStrings, qh, best, opts), full);
	assert.deepStrictEqual(core.parseStringsFromCode(full), strings);
	// a table declaration without a lookup after it is not patched either
	const noLookup = full.replace(/\tint stringIndex = HASH_TABLE\[.*\];\n/, "");
	assert.strictEqual(core.updateCCodeWithSolution(noLookup, qh, best, opts), full);
}

// updateCCodeMetadata without a string list reads the STRINGS initializer
// (it used to count every line of the C code as a string)
{
	const code =
		"/* Built with QuickHashGen */\nstatic int lookup(int n, const char* s) {\n" +
		'\tstatic const char* STRINGS[2] = {\n\t\t"a", "bbb", "cc"\n\t};\n\tif (n < 0 || n > 0) return -1;\n}\n';
	const updated = core.updateCCodeMetadata(code);
	assert(updated.includes("STRINGS[3]"), updated);
	assert(updated.includes("if (n < 1 || n > 3)"), updated);
}

// invalidateZeroTerminatedExpression: unguarded p[minLength] reads the terminator
{
	const code = (expr) =>
		'static const char* STRINGS[2] = { "ab", "abc" };\n\tstatic const int HASH_TABLE[4] = {\n\t\t0, 1, -1, -1\n\t};\n\tint stringIndex = HASH_TABLE[' +
		expr +
		"];\n";
	const unsafe = code("(p[2] + n) & 3u");
	const invalidated = core.invalidateZeroTerminatedExpression(unsafe, 2);
	assert(!invalidated.includes("p[2]") && invalidated.includes("HASH_TABLE[/* stale"), invalidated);
	for (const safe of ["(p[1] + n) & 3u", "((2 < n ? p[2] : 0) + p[0]) & 3u"]) {
		assert.strictEqual(core.invalidateZeroTerminatedExpression(code(safe), 2), code(safe));
	}
}

// An empty string without zero termination must never be read unguarded (it used
// to emit p[0] for n == 0: nextInt(0) gave NaN, used as index 0)
{
	const strings = ["", "ab", "abc", "xyz"];
	for (let seed = 1; seed <= 30; ++seed) {
		const qh = new core.QuickHashGen(strings, 4, 32, false, true, true, false, false, seed);
		const rng = new core.XorshiftPRNG2x32(seed);
		let best = null;
		while (qh.getTestedCount() < 1000) {
			const found = core.scheduleStep(qh, best, rng, strings.length, 1000 - qh.getTestedCount());
			if (found && (best === null || found.cost < best.cost)) best = found;
		}
		const expr = qh.generateCExpression(best).replace(/\(\d+ < n \? p\[\d+\] : 0\)/g, "");
		assert(!/p\[/.test(expr), "unguarded read for seed " + seed + ": " + qh.generateCExpression(best));
	}
}

// "(void) p;" is emitted only when the hash expression reads no characters (else
// -Wall warns about an unused p), and patching keeps it in sync with the expression
{
	const UNUSED = "\t(void) p; /* the hash expression reads no characters */\n";
	const opts = { zeroTerminated: true, functionName: "lookup", header: "/* Built with QuickHashGen */\n", includeSeedComment: true };
	const solve = (strings, seed) => {
		const b = core.computeTableBounds(strings);
		const qh = new core.QuickHashGen(strings, b.minSize, b.maxSize, true, true, true, false, false, seed);
		const rng = new core.XorshiftPRNG2x32(seed);
		let best = null;
		while (qh.getTestedCount() < 1000) {
			const found = core.scheduleStep(qh, best, rng, strings.length, 1000 - qh.getTestedCount());
			if (found && (best === null || found.cost < best.cost)) best = found;
		}
		return { qh, best, full: qh.generateCOutput(core.makeCTemplate(opts), best) };
	};
	const byLength = solve(["a", "bb", "ccc"], 1); // n alone separates these
	assert(!byLength.qh.generateCExpression(byLength.best).includes("p["), byLength.full);
	assert(byLength.full.includes(UNUSED), byLength.full);
	const byChars = solve(["ab", "cd", "ef"], 1); // same length: must read characters
	assert(byChars.qh.generateCExpression(byChars.best).includes("p["), byChars.full);
	assert(!byChars.full.includes("(void) p;"), byChars.full);
	// patching adds the line when the new expression doesn't read p, and removes it when it does
	assert.strictEqual(core.updateCCodeWithSolution(byLength.full.replace(UNUSED, ""), byLength.qh, byLength.best, opts), byLength.full);
	const withStale = byChars.full.replace("(const unsigned char*) s;\n", "(const unsigned char*) s;\n" + UNUSED);
	assert.strictEqual(core.updateCCodeWithSolution(withStale, byChars.qh, byChars.best, opts), byChars.full);
}

console.log("C code helper tests passed");
