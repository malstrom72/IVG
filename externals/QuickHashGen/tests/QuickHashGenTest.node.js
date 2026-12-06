// Emits a self-checking C++ program for tests/fuzzLoop.sh: a random string set,
// the lookup QuickHashGen generates for it, and a main() that looks up every
// string plus non-members. Odd seeds use zero-terminated mode, even seeds
// "zero termination not required". Keys are copied into heap buffers of exactly
// their size (plus the terminator only in zero-terminated mode), so a build with
// -fsanitize=address reports any read past the string.
var quickHashGen = require("../QuickHashGenCore");

var QuickHashGen = quickHashGen.QuickHashGen;
var XorshiftPRNG2x32 = quickHashGen.XorshiftPRNG2x32;

var MAX_COMPLEXITY = 32;
var MAX_SIZE_MULTIPLIER = 8;

var seed = process.argv[2] ? parseInt(process.argv[2], 10) : (Math.random() * 1000000 + 1) | 0;
var zeroTerminated = seed % 2 === 1;
process.stdout.write("// seed: " + seed + (zeroTerminated ? " (zero terminated)" : " (zero termination not required)") + "\n");
// Dedicated PRNG for generating the random string set.
var rnd = new XorshiftPRNG2x32(seed);

function randomWord() {
	var wordLength = rnd.nextInt(20);
	var word = "";
	for (var j = 0; j < wordLength; ++j) {
		word += String.fromCharCode(1 + rnd.nextInt(256 - 1));
	}
	return word;
}

var wordCount = rnd.nextInt(100) + 1;
var strings = [];
var didStrings = Object.create(null);
for (var i = 0; i < wordCount; ++i) {
	var word = randomWord();
	if (!(word in didStrings)) {
		didStrings[word] = true;
		strings.push(word);
	}
}

// Non-members: random words, and members with one byte changed, cut or extended.
var others = [];
for (var i = 0; i < 2 * strings.length + 10; ++i) {
	var base = strings[rnd.nextInt(strings.length)];
	var kind = rnd.nextInt(4);
	var other;
	if (kind === 0 || base.length === 0) other = randomWord();
	else if (kind === 1) {
		var at = rnd.nextInt(base.length);
		other = base.slice(0, at) + String.fromCharCode(1 + rnd.nextInt(255)) + base.slice(at + 1);
	} else if (kind === 2) other = base.slice(0, rnd.nextInt(base.length));
	else other = base + String.fromCharCode(1 + rnd.nextInt(255));
	if (!(other in didStrings)) {
		didStrings[other] = true;
		others.push(other);
	}
}

var minSize;
for (minSize = 1; strings.length > minSize; minSize <<= 1);
var maxSize = minSize * MAX_SIZE_MULTIPLIER;

// Seed QuickHashGen's internal PRNG deterministically so that a given seed
// for this test produces identical behaviour across runs.
// Without explicit seeds QuickHashGen would fall back to Math.random(),
// resulting in nondeterministic failures when running tests/fuzzLoop.sh.
var hashSeed0 = rnd.nextInt32();
var hashSeed1 = rnd.nextInt32();
var theHashMaker = new QuickHashGen(strings, minSize, maxSize, zeroTerminated, true, true, false, false, hashSeed0, hashSeed1);

var found = null;
while (found === null) {
	var complexity = theHashMaker.randomInt(MAX_COMPLEXITY) + 1;
	found = theHashMaker.search(complexity, 100000, Infinity);
}

// Verify generated JS hash implementations before emitting C++.
var jsExpr = theHashMaker.generateJSExpression(found);
var evalFn;
try {
	evalFn = eval("(function(n,w){ return " + jsExpr + "; })");
} catch (e) {
	console.error("Eval compile error: " + (e && e.message ? e.message : String(e)));
	process.exit(1);
}
var jsFn = theHashMaker.generateJSEvaluator(found);
// Prepare input arrays with zero padding up to the longest string.
var maxLen = 0;
for (var i = 0; i < strings.length; ++i) {
	var L = strings[i].length;
	if (L > maxLen) maxLen = L;
}
for (var j = 0; j < strings.length; ++j) {
	var str = strings[j];
	var n = str.length;
	var arr = new Array(maxLen + 1);
	for (var k = 0; k <= maxLen; ++k) {
		arr[k] = k < n ? str.charCodeAt(k) : 0;
	}
	var h1 = evalFn(n, arr);
	var h2 = jsFn(n, arr);
	if (h1 !== h2) {
		console.error("JS expression and function mismatch on #" + j);
		process.exit(1);
	}
	if (found.table[h1] !== j) {
		console.error("JS lookup mismatch on #" + j);
		process.exit(1);
	}
}

var template =
	"#include <cassert>\n" +
	"#include <cstdio>\n" +
	"#include <cstdlib>\n" +
	"#include <cstring>\n" +
	"\n" +
	quickHashGen.makeCTemplate({ zeroTerminated: zeroTerminated, functionName: "lookup", header: "", includeAssert: true });
var main =
	"\n" +
	"static int lookupCopy(const char* key, int n) {\n" +
	"\t// Exactly n bytes (+ terminator if required), so ASan catches reads past the key.\n" +
	"\tchar* buffer = (char*) malloc(n + " +
	(zeroTerminated ? 1 : 0) +
	");\n" +
	"\tif (n > 0) memcpy(buffer, key, n);\n" +
	(zeroTerminated ? "\tbuffer[n] = '\\0';\n" : "") +
	"\tint result = lookup(n, buffer);\n" +
	"\tfree(buffer);\n" +
	"\treturn result;\n" +
	"}\n" +
	"\n" +
	"int main() {\n" +
	"\tstatic const char* KEYS[" +
	strings.length +
	"] = {\n\t\t" +
	quickHashGen.stringListToC(strings, 80, "\t\t") +
	"\n\t};\n" +
	"\tfor (int i = 0; i < " +
	strings.length +
	"; ++i) {\n" +
	"\t\tint j = lookupCopy(KEYS[i], (int) strlen(KEYS[i]));\n" +
	'\t\tif (j != i) { printf("BAD!! member %d -> %d\\n", i, j); return 1; }\n' +
	"\t}\n" +
	"\tstatic const char* OTHERS[" +
	(others.length + 1) +
	"] = {\n\t\t" +
	quickHashGen.stringListToC(others.concat([""]), 80, "\t\t") +
	"\n\t};\n" +
	"\tfor (int i = 0; i < " +
	others.length +
	"; ++i) {\n" +
	"\t\tint j = lookupCopy(OTHERS[i], (int) strlen(OTHERS[i]));\n" +
	'\t\tif (j != -1) { printf("BAD!! non-member %d -> %d\\n", i, j); return 1; }\n' +
	"\t}\n" +
	'\tprintf("GOOD!!\\n");\n' +
	"\treturn 0;\n" +
	"}\n";

process.stdout.write(theHashMaker.generateCOutput(template, found) + main);
process.exit(0);
