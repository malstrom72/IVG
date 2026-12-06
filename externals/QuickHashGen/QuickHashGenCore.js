"use strict";
// Core hashing algorithm extracted for reuse in browser and CLI tools.

// Enable debug assertions by setting NODE_ENV=development.
var DEBUG = typeof process !== "undefined" && process && process.env && process.env.NODE_ENV === "development";

var assert;
if (DEBUG) {
	var AssertionError = function (message) {
		this.name = "AssertionError";
		this.message = message || "";
	};
	AssertionError.prototype = Error.prototype;
	assert = function (condition, message) {
		if (!condition) {
			if (typeof console !== "undefined" && typeof console.assert === "function") {
				console.assert(condition, message);
			}
			throw new AssertionError(message);
		}
	};
} else {
	assert = function () {};
}

var C_ESCAPE_CHARS = "\\\"\'abfnrtv?";

var C_ESCAPE_CODES = "\\\"\'\x07\b\f\n\r\t\v?";

if (DEBUG) assert(C_ESCAPE_CODES.length === C_ESCAPE_CHARS.length, "C_ESCAPE_CODES.length === C_ESCAPE_CHARS.length");

function XorshiftPRNG2x32(seed0, seed1) {
	if (typeof seed0 === "undefined") seed0 = 123456789;
	if (typeof seed1 === "undefined") seed1 = 362436069;

	var px = seed0;
	var py = seed1;

	function next() {
		var t = px ^ (px << 10);
		px = py;
		py = py ^ (py >>> 13) ^ t ^ (t >>> 10);
	}

	this.nextInt32 = function () {
		next();
		return py >>> 0;
	};

	this.nextFloat = function () {
		next();
		return (py >>> 0) * 2.3283064365386962890625e-10 + (px >>> 0) * 5.42101086242752217003726400434970855712890625e-20;
	};

	this.nextInt = function (max) {
		next();
		return (py >>> 0) % max;
	};

	this.clone = function () {
		return new XorshiftPRNG2x32(px, py);
	};
}

// QuickHashGen works on byte strings: JS strings whose char codes are all
// 0-255, one char per byte of the C string. Text is converted with UTF-8, the
// same way a C compiler stores a UTF-8 source string in a char array.
function utf8FromCodePoint(c) {
	if (c < 0x80) return String.fromCharCode(c);
	if (c < 0x800) return String.fromCharCode(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
	if (c < 0x10000) return String.fromCharCode(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
	return String.fromCharCode(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 0x3f), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
}

// Encodes a JS (UTF-16) string as a UTF-8 byte string. Lone surrogates become U+FFFD.
function utf8Encode(s) {
	if (!/[^\x00-\x7f]/.test(s)) return s;
	var o = "";
	for (var i = 0; i < s.length; ++i) {
		var c = s.charCodeAt(i);
		if (c >= 0xd800 && c <= 0xdbff && i + 1 < s.length) {
			var d = s.charCodeAt(i + 1);
			if (d >= 0xdc00 && d <= 0xdfff) {
				c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00);
				++i;
			}
		}
		if (c >= 0xd800 && c <= 0xdfff) c = 0xfffd;
		o += utf8FromCodePoint(c);
	}
	return o;
}

// Parses a C string or character literal at the start of s and returns the pair
// [ byte string, number of chars of s consumed ]. Plain characters are stored as
// UTF-8, \u / \U escapes as the UTF-8 of their code point, and \x / octal escapes
// as one byte each.
function parseCString(s) {
	if (DEBUG) assert(s[0] === '\"' || s[0] === "'", "s[0] === '\"' || s[0] === '\''");

	var o = "";
	var i = 1;
	var b = 1;
	var endChar = s[0];

	while (i < s.length && s[i] !== endChar && s[i] !== "\r" && s[i] !== "\n") {
		if (s[i] === "\\") {
			if (i + 1 >= s.length) throw new Error("Unterminated C escape sequence");
			o += utf8Encode(s.substring(b, i));
			var c = s[i + 1];
			i += 2;
			var index = C_ESCAPE_CHARS.indexOf(c);
			if (index >= 0) o += C_ESCAPE_CODES[index];
			else {
				b = i;
				switch (c) {
					case "\r":
						if (i < s.length && s[i] === "\n") ++i;
						break;
					case "\n":
						break;

					case "u":
					case "U":
						var digits = c === "u" ? 4 : 8;
						while (i < s.length && "0123456789abcdefABCDEF".indexOf(s[i]) >= 0 && i < b + digits) ++i;
						if (i !== b + digits) throw new Error("Illegal C escape sequence");
						var cp = parseInt(s.substring(b, i), 16);
						if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) throw new Error("Illegal C escape sequence");
						o += utf8FromCodePoint(cp);
						break;

					case "x":
						while (i < s.length && "0123456789abcdefABCDEF".indexOf(s[i]) >= 0) ++i;
						if (i === b) throw new Error("Illegal C escape sequence");
						var hex = parseInt(s.substring(b, i), 16);
						if (hex > 0xff) throw new Error("C escape sequence out of range");
						o += String.fromCharCode(hex);
						break;

					default:
						b = --i;
						while (i < s.length && "01234567".indexOf(s[i]) >= 0 && i < b + 3) ++i;
						if (i === b) throw new Error("Illegal C escape sequence");
						var oct = parseInt(s.substring(b, i), 8);
						if (oct > 0xff) throw new Error("C escape sequence out of range");
						o += String.fromCharCode(oct);
						break;
				}
			}
			b = i;
		} else {
			++i;
		}
	}
	if (s[i] !== endChar) throw new Error("Unterminated C string");
	return [o + utf8Encode(s.substring(b, i)), i + 1];
}

function toHex(i, length) {
	if (DEBUG) assert(1 <= length && length <= 16, "1 <= length && length <= 16");
	var s = i.toString(16);
	return ("0000000000000000".slice(0, length - s.length) + s).slice(-length);
}

// Formats a byte string (see utf8Encode) as a C string literal. A "?" that
// follows a "?" is written as "\?", so the literal never contains "??", which
// starts a trigraph (e.g. "??!" is "|") in compilers that enable them.
function escapeCString(s) {
	if (/[^\x00-\xff]/.test(s)) throw new Error("escapeCString expects a byte string (char codes 0-255)");
	var o = '"';
	var b = 0;
	var forbid = "";
	for (var i = 0; i < s.length; ++i) {
		var c = s[i];
		var v = c.charCodeAt(0);
		if (v < 32 || v >= 127 || c === '\"' || c === "\\" || (c === "?" && i > 0 && s[i - 1] === "?") || forbid.indexOf(c) >= 0) {
			forbid = "";
			o += s.substring(b, i);
			var index = C_ESCAPE_CODES.indexOf(c);
			if (index >= 0) {
				o += "\\" + C_ESCAPE_CHARS[index];
			} else if (v === 0) {
				o += "\\0";
				forbid = "01234567";
			} else {
				o += "\\x" + toHex(v, 2);
				forbid = "0123456789abcdefABCDEF";
			}
			b = i + 1;
		} else {
			forbid = "";
		}
	}
	o += s.substring(b, i) + '"';
	//	process.stderr.write(s + " -> " + o + " -> " + parseCString(o)[0] + "\n");
	if (DEBUG) assert(parseCString(o)[0] === s, "parseCString(o)[0] === s");
	return o;
}

if (DEBUG) {
	// Quick-and-dirty tests
	var p = parseCString('"ab\\0cdef\\\\gjio\\n\\\r\nx\\x45\\u0045\\u0123\\?\\053\\1012end"slack');
	assert(p[0] === "ab\0cdef\\gjio\nxEE\xc4\xa3?+A2end" && p[1] === 52);
	assert(escapeCString("hej \n \x22''\\ \x04 \xe2\x90\x94 \0 \r du") === '"hej \\n \\"\'\'\\\\ \\x04 \\xe2\\x90\\x94 \\0 \\r du"');
	assert(escapeCString("\x050018efgef") === '"\\x05\\x30\\x30\\x31\\x38\\x65\\x66gef"'); // \x in C++ is greedy (stupid)
	assert(utf8Encode("caf\u00e9 \u2414 \ud83d\ude00") === "caf\xc3\xa9 \xe2\x90\x94 \xf0\x9f\x98\x80");
}

function stringListToC(strings, maxCols, pre) {
	var s = "";
	var l = "";
	var n = strings.length;
	for (var i = 0; i < n; ++i) {
		var w = escapeCString(strings[i]);
		if (i < n - 1) {
			w += ", ";
		}
		if (l.length + w.length > maxCols && l !== "") {
			s += l + "\n" + pre;
			l = "";
		}
		l += w;
	}
	return s + l;
}

var RADIX_PREFIXES = { 8: "0", 10: "", 16: "0x" };

function numberListToC(numbers, elementsPerLine, radix, pre) {
	if (DEBUG) assert(radix === 0 || radix in RADIX_PREFIXES, "radix === 0 || radix in RADIX_PREFIXES");
	var s = "";
	var n = numbers.length;
	for (var i = 0; i < n; ++i) {
		s += radix === 0 ? numbers[i] : RADIX_PREFIXES[radix] + numbers[i].toString(radix);
		if (i < n - 1) {
			s += ", ";
			if (i % elementsPerLine === elementsPerLine - 1) {
				s += "\n" + pre;
			}
		}
	}
	return s;
}

if (!("imul" in Math)) {
	// From https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Math/imul
	Math.imul = function (a, b) {
		var ah = (a >>> 16) & 0xffff;
		var al = a & 0xffff;
		var bh = (b >>> 16) & 0xffff;
		var bl = b & 0xffff;
		// the shift by 0 fixes the sign on the high part
		// the final |0 converts the unsigned value into a signed value
		return (al * bl + (((ah * bl + al * bh) << 16) >>> 0)) | 0;
	};
}

function QuickHashGen(
	strings,
	minTableSize,
	maxTableSize,
	zeroTerminated,
	allowMultiplication,
	allowLength,
	useEvalEngine,
	evalTest,
	seed0,
	seed1,
) {
	var stringSet = Object.create(null);

	// Each QuickHashGen instance maintains its own PRNG to avoid global state.
	if (typeof seed0 === "undefined") {
		seed0 = (Math.random() * 0x100000000) >>> 0;
		seed1 = (Math.random() * 0x100000000) >>> 0;
	} else if (typeof seed1 === "undefined") {
		seed1 = 362436069;
	}
	var prng = new XorshiftPRNG2x32(seed0, seed1);
	this.randomInt = function (max) {
		return prng.nextInt(max);
	};
	this.getSeed = function () {
		return seed0;
	};

	var maxLength = 0;
	var minLength = 10000000;
	for (var i = 0; i < strings.length; ++i) {
		var s = strings[i];
		if (/[^\x00-\xff]/.test(s)) {
			throw new Error("String #" + i + " is not a byte string (char codes 0-255); convert text with utf8Encode()");
		}
		if (s.indexOf("\0") >= 0) {
			// The generated lookup confirms a hit with strcmp / strncmp, which stop at the first zero byte.
			throw new Error("String " + escapeCString(s) + " contains a zero byte, which the generated lookup cannot compare");
		}
		if (Object.prototype.hasOwnProperty.call(stringSet, s)) {
			throw new Error("String " + escapeCString(s) + " appears more than once");
		}
		stringSet[s] = 1;
		var n = s.length;
		minLength = Math.min(n, minLength);
		maxLength = Math.max(n, maxLength);
	}

	var stringChars = new Array(strings.length);
	for (var i = 0; i < strings.length; ++i) {
		var n = strings[i].length;
		var a = new Array(maxLength + 1);
		for (var j = 0; j <= maxLength; ++j) {
			var c = j < n ? strings[i].charCodeAt(j) : 0;
			a[j] = c;
		}
		stringChars[i] = a;
	}

	var safeLength = zeroTerminated ? minLength + 1 : minLength;

	if (typeof useEvalEngine === "undefined") useEvalEngine = false;
	if (typeof evalTest === "undefined") evalTest = false;

	function verifyEval(foundSolution) {
		var r = buildExpression(foundSolution);
		var expr = "(" + r.exprObj.js + ") & " + r.mask;
		var fn;
		try {
			fn = eval("(function(n,w){return " + expr + ";})");
		} catch (e) {
			throw new Error("Eval compile error: " + (e && e.message ? e.message : String(e)));
		}
		var minLen = Infinity;
		for (var i = 0; i < strings.length; ++i) {
			var L = strings[i].length;
			if (L < minLen) minLen = L;
		}
		if (!isFinite(minLen)) return { checked: 0 };
		var padLen = zeroTerminated ? minLen + 1 : minLen;
		var mod = foundSolution.table.length;
		for (var j = 0; j < strings.length; ++j) {
			var str = strings[j];
			var n = str.length;
			var arr = new Array(Math.max(padLen, n));
			for (var k = 0; k < arr.length; ++k) {
				// Unsigned bytes, as in search() and in the C code's const unsigned char* p.
				arr[k] = k < n ? str.charCodeAt(k) : 0;
			}
			var idx;
			try {
				idx = fn(n, arr) & (mod - 1);
			} catch (e2) {
				throw new Error("Eval runtime error on #" + j + ": " + (e2 && e2.message ? e2.message : String(e2)));
			}
			var idxFunc = foundSolution.hashes[j] & (mod - 1);
			if (idx !== idxFunc || foundSolution.table[idx] !== j) {
				throw new Error("Eval mismatch on #" + j);
			}
		}
		return { checked: strings.length };
	}

	function generateRandomExpression(rnd, complexity, constantMask, cpp, compact) {
		// Unified generator: builds a single AST that yields
		//  - .c  : C/C++ source
		//  - .js : JS source equivalent
		//  - .fn : CSP-safe evaluator
		// RNG decisions are identical regardless of cpp/js to keep PRNG in sync.
		// Each node records in .u whether its C expression has unsigned type.
		// n, p[i] and (i < n ? p[i] : 0) are int; constants carry a "u" suffix.
		function leaf_n() {
			return {
				prec: 4,
				u: false,
				c: "n",
				js: "n",
				fn: function (n, w) {
					return n | 0;
				},
				cost: 16,
			};
		}
		function leaf_const() {
			var k = (rnd.nextInt32() & constantMask) | 0;
			var s = String(k);
			return {
				prec: 4,
				u: true,
				c: s + "u",
				js: s,
				fn: function () {
					return k;
				},
				cost: 8,
			};
		}
		function leaf_w_in() {
			if (safeLength === 0) {
				// An empty string without zero termination: no p[i] is safe to read
				// unguarded (and nextInt(0) would give NaN), so guard p[0] by n.
				rnd.nextInt(1);
				return guarded_w(0);
			}
			var idx = rnd.nextInt(safeLength) | 0;
			return {
				prec: 4,
				u: false,
				c: "p[" + idx + "]",
				js: "(w[" + idx + "]|0)",
				fn: function (n, w) {
					return w[idx] | 0;
				},
				cost: 32,
			};
		}
		function leaf_w_out() {
			var span = (maxLength - safeLength) | 0;
			return guarded_w((rnd.nextInt(Math.max(1, span)) + safeLength) | 0);
		}
		function guarded_w(i) {
			return {
				prec: 4,
				u: false,
				c: "(" + i + " < n ? p[" + i + "] : 0)",
				js: "(w[" + i + "]|0)",
				fn: function (n, w) {
					return w[i] | 0;
				},
				cost: 48,
			};
		}
		function needsPar(a, prec) {
			return !compact || a.prec < prec;
		}
		function wrapC(a, prec) {
			return needsPar(a, prec) ? "(" + a.c + ")" : a.c;
		}
		function wrapJ(a, prec) {
			return needsPar(a, prec) ? "(" + a.js + ")" : a.js;
		}
		function bin(a, b, op, prec, evalFn, opCost) {
			var cLeft = wrapC(a, prec);
			var needRightPar = op === "-" && b.prec === prec;
			var cRight = needRightPar ? "(" + b.c + ")" : wrapC(b, prec);
			var jLeft = wrapJ(a, prec);
			var jRight = needRightPar ? "(" + b.js + ")" : wrapJ(b, prec);
			var c = cLeft + " " + op + " " + cRight;
			var j = jLeft + " " + op + " " + jRight;
			return {
				prec: prec,
				u: a.u || b.u,
				c: c,
				js: j,
				fn: function (n, w) {
					return evalFn(a.fn(n, w), b.fn(n, w));
				},
				cost: a.cost + b.cost + opCost,
			};
		}
		// Shifts in the generated expressions need to behave identically
		// in C and JavaScript.  Right shifts in particular must be
		// logical, because the C code operates on unsigned values.
		// Using JavaScript's arithmetic ">>" caused discrepancies
		// between the JS verification and the generated C program for
		// certain inputs.
		function sh(a, dir, shamt, opCost) {
			var j, c;
			if (dir === "<<") {
				j = wrapJ(a, 1) + " << " + shamt;
				c = "(0u + " + wrapC(a, 1) + ") << " + shamt;
				return {
					prec: 1,
					u: true,
					c: c,
					js: j,
					fn: function (n, w) {
						var v = a.fn(n, w) | 0;
						return (v << shamt) | 0;
					},
					cost: a.cost + opCost,
				};
			} else {
				j = wrapJ(a, 1) + " >>> " + shamt;
				c = "(0u + " + wrapC(a, 1) + ") >> " + shamt;
				return {
					prec: 1,
					u: true,
					c: c,
					js: j,
					fn: function (n, w) {
						var v = a.fn(n, w) | 0;
						return (v >>> shamt) | 0;
					},
					cost: a.cost + opCost,
				};
			}
		}
		// Multiplications must be unsigned in C: Math.imul wraps at 32 bits,
		// but a signed int product that overflows (e.g. p[0] * p[1] * p[2] *
		// p[3]) is undefined behaviour.  The compact printer emits nested
		// products as one flat chain ("a * (b * c)" becomes "a * b * c"),
		// which C evaluates left to right, so every partial product of the
		// chain must be unsigned.  It is enough that the first or second
		// factor of the chain is unsigned.  .lu records whether a product's
		// own chain starts with an unsigned factor.  Otherwise the left
		// operand is promoted with "0u +", the same way sh() does it.
		function leadU(x) {
			return x.lu !== undefined ? x.lu : x.u;
		}
		function mul(a, b, opCost) {
			var promote = !a.u && !leadU(b);
			var c = promote ? "(0u + " + wrapC(a, 1) + ") * " + wrapC(b, 3) : wrapC(a, 3) + " * " + wrapC(b, 3);
			var j = "Math.imul(" + a.js + ", " + b.js + ")";
			return {
				prec: 3,
				u: true,
				lu: promote || leadU(a),
				c: c,
				js: j,
				fn: function (n, w) {
					return Math.imul(a.fn(n, w), b.fn(n, w));
				},
				cost: a.cost + b.cost + opCost,
			};
		}
		var OPS = [
			[
				16,
				1,
				1,
				function () {
					return leaf_n();
				},
			],
			[
				8,
				1,
				1,
				function () {
					return leaf_const();
				},
			],
			[
				32,
				1,
				1,
				function () {
					return leaf_w_in();
				},
			],
			[
				48,
				2,
				2,
				function () {
					return leaf_w_out();
				},
			],
			[
				1,
				2,
				Infinity,
				function (c) {
					var a = rndExpr(c - 1, 1);
					var shv = (rnd.nextInt(31) + 1) | 0;
					return sh(a, "<<", shv, 1);
				},
			],
			[
				1,
				2,
				Infinity,
				function (c) {
					var a = rndExpr(c - 1, 1);
					var shv = (rnd.nextInt(31) + 1) | 0;
					return sh(a, ">>", shv, 1);
				},
			],
			[
				2,
				2,
				Infinity,
				function (c) {
					var b = rnd.nextInt(c - 1) + 1;
					var L = rndExpr(b, 2),
						R = rndExpr(c - b, 2);
					return bin(
						L,
						R,
						"+",
						2,
						function (x, y) {
							return (x + y) | 0;
						},
						2,
					);
				},
			],
			[
				2,
				2,
				Infinity,
				function (c) {
					var b = rnd.nextInt(c - 1) + 1;
					var L = rndExpr(b, 2),
						R = rndExpr(c - b, 3);
					return bin(
						L,
						R,
						"-",
						2,
						function (x, y) {
							return (x - y) | 0;
						},
						2,
					);
				},
			],
			[
				1,
				2,
				Infinity,
				function (c) {
					var b = rnd.nextInt(c - 1) + 1;
					var L = rndExpr(b, 0),
						R = rndExpr(c - b, 0);
					return bin(
						L,
						R,
						"^",
						0,
						function (x, y) {
							return (x ^ y) | 0;
						},
						1,
					);
				},
			],
			[
				4,
				2,
				Infinity,
				function (c) {
					var b = rnd.nextInt(c - 1) + 1;
					var L = rndExpr(b, 3),
						R = rndExpr(c - b, 3);
					return mul(L, R, 4);
				},
			],
		];
		var opFrom = allowLength ? 0 : 1;
		var opCount = OPS.length - (allowMultiplication ? 0 : 1) - (allowLength ? 0 : 1);
		function rndExpr(c, prec) {
			if (DEBUG) assert(c > 0, "c>0");
			var op;
			do {
				op = OPS[opFrom + rnd.nextInt(opCount)];
			} while (c < op[1] || c > op[2]);
			return op[3](c);
		}
		var root = rndExpr(complexity, 0);
		return {
			c: root.c,
			js: root.js,
			fn: function (n, w) {
				return root.fn(n, w) | 0;
			},
			cost: root.cost,
		};
	}

	var tried = [];
	var triedCounter = 0;
	var counter = 0;
	var collisions = [];

	this.search = function (complexity, iterations, maxCost) {
		maxCost = typeof maxCost === "number" ? maxCost : Infinity;
		if (DEBUG) {
			assert(0 < complexity, "0 < complexity");
			assert(
				minTableSize | (0 === minTableSize) && (minTableSize & (minTableSize - 1)) === 0,
				"minTableSize | 0 === minTableSize && (minTableSize & (minTableSize - 1)) === 0",
			);
			assert(
				maxTableSize | (0 === maxTableSize) && (maxTableSize & (maxTableSize - 1)) === 0,
				"maxTableSize | 0 === maxTableSize && (maxTableSize & (maxTableSize - 1)) === 0",
			);
		}
		if (!(complexity in tried)) {
			tried[complexity] = Object.create(null);
		}

		var stringsCount = strings.length;
		var hashes = new Array(stringsCount);
		var minTableCost = 0;
		for (var t = minTableSize; t > 1; t >>= 1) minTableCost += 16;

		var rnd = prng;
		for (var i = 0; i < iterations; ++i) {
			var prngCopy = rnd.clone();
			var exprObj = generateRandomExpression(rnd, complexity, maxTableSize - 1, false, false);
			var expr = exprObj.js;
			var exprCost = exprObj.cost;

			// Count every attempted expression towards the global test budget,
			// even if we skip it due to being a duplicate at low complexity.
			// This keeps progress monotonic and avoids stalls when many
			// low-complexity duplicates are generated.
			++triedCounter;

			if (complexity > 4 || !(expr in tried[complexity])) {
				if (complexity <= 4) {
					tried[complexity][expr] = true;
				}
				if (exprCost + minTableCost > maxCost) continue;
				var func;
				if (useEvalEngine) {
					try {
						func = eval("(function(n, w){return " + expr + ";})");
					} catch (_) {
						continue;
					}
				} else {
					func = exprObj.fn;
				}

				for (var j = 0; j < stringsCount; ++j) {
					hashes[j] = func(strings[j].length, stringChars[j]);
				}

				var tableSize = minTableSize;
				var tableCost = minTableCost;
				var found = false;
				while (!found && tableSize <= maxTableSize && exprCost + tableCost <= maxCost) {
					var j = 0;
					var hash;
					while (j < stringsCount && collisions[(hash = hashes[j] & (tableSize - 1))] !== counter) {
						collisions[hash] = counter;
						++j;
					}
					counter = (counter + 1) | 0;
					if (j === stringsCount) {
						found = true;
					} else {
						tableSize <<= 1;
						tableCost += 16;
					}
				}

				if (found && exprCost + tableCost <= maxCost) {
					var table = new Array(tableSize);
					for (var j = 0; j < tableSize; ++j) table[j] = -1;
					for (var j = 0; j < stringsCount; ++j) {
						var hash = func(strings[j].length, stringChars[j]) & (tableSize - 1);
						if (DEBUG) assert(table[hash] === -1, "table[hash] === -1");
						table[hash] = j;
					}
					var result = {
						complexity: complexity,
						cost: exprCost + tableCost,
						prng: prngCopy,
						table: table,
						hashes: hashes,
					};
					if (evalTest) result.evalInfo = verifyEval(result);
					return result;
				}
			}
		}
		return null;
	};

	this.getTestedCount = function () {
		return triedCounter;
	};

	function buildExpression(foundSolution) {
		var exprObj = generateRandomExpression(foundSolution.prng.clone(), foundSolution.complexity, maxTableSize - 1, true, true);
		var mask = foundSolution.table.length - 1;
		return { exprObj: exprObj, mask: mask };
	}

	this.generateCExpression = function (foundSolution) {
		var r = buildExpression(foundSolution);
		return "(" + r.exprObj.c + ") & " + r.mask + "u";
	};

	this.generateJSExpression = function (foundSolution) {
		var r = buildExpression(foundSolution);
		return "(" + r.exprObj.js + ") & " + r.mask;
	};

	this.generateJSEvaluator = function (foundSolution) {
		var r = buildExpression(foundSolution);
		return function (n, w) {
			return r.exprObj.fn(n, w) & r.mask;
		};
	};

	this.generateCOutput = function (template, foundSolution) {
		var cExpression = this.generateCExpression(foundSolution);

		var replaceMap = {
			minLength: function () {
				return minLength;
			},
			maxLength: function () {
				return maxLength;
			},
			stringCount: function () {
				return strings.length;
			},
			stringList: function (pre) {
				return stringListToC(strings, 80, pre);
			},
			tableSize: function () {
				return foundSolution.table.length;
			},
			tableData: function (pre) {
				return numberListToC(foundSolution.table, 16, 0, pre);
			},
			unusedPointer: function () {
				return cExpression.indexOf("p[") < 0 ? UNUSED_POINTER_LINE : "";
			},
			hashExpression: function () {
				return cExpression;
			},
			stringDescription: function () {
				return zeroTerminated ? "zero terminated" : "zero termination not required";
			},
			seed: function () {
				return seed0;
			},
		};

		var output = "";
		var input = template;
		while (input !== "") {
			var index = input.indexOf("${");
			index = index < 0 ? input.length : index;
			output += input.slice(0, index);
			input = input.slice(index);
			if (input !== "") {
				var pre = output.slice(output.lastIndexOf("\n") + 1);
				index = input.indexOf("}");
				index = index < 0 ? input.length : index;
				output += replaceMap[input.slice(2, index)](pre);
				input = input.slice(index + 1);
			}
		}

		return output;
	};

	// Optional helper for shared schedulers (UI/CLI).
	this.getStringsLength = function () {
		return strings.length;
	};
}

function parseQuickHashGenInput(text) {
	var lines = text.split("\n");
	var strings = [];
	for (var i = 0; i < lines.length; ++i) {
		var s = lines[i].trim();
		if (s.length && (s[0] === '\"' || s[0] === "'")) {
			var o = 0;
			while (o < s.length) {
				var parsed = parseCString(s.slice(o));
				strings.push(parsed[0]);
				o += parsed[1];
				while (" \t\v\n\r".indexOf(s[o]) >= 0) ++o;
				if (s[o] === ",") ++o;
				while (" \t\v\n\r".indexOf(s[o]) >= 0) ++o;
				if (o < s.length && !(s[o] === '\"' || s[o] === "'")) {
					throw new Error("Invalid input");
				}
			}
		} else if (s.length) {
			strings.push(utf8Encode(s));
		}
	}
	return strings;
}

// Returns the strings of the STRINGS initializer in C code, or null if the code
// has no STRINGS array.
function parseStringsArrayFromC(code) {
	var p = code.indexOf("STRINGS");
	if (p < 0) return null;
	p = code.indexOf("{", p);
	if (p < 0) throw new Error("No '{' after STRINGS.");
	var i = p + 1,
		depth = 1,
		body = "";
	while (i < code.length && depth > 0) {
		var ch = code[i++];
		if (ch === "{") depth++;
		else if (ch === "}") depth--;
		if (depth > 0) body += ch;
	}
	var out = [],
		j = 0;
	while (j < body.length) {
		while (j < body.length && body[j] !== '"' && body[j] !== "'") j++;
		if (j >= body.length) break;
		var parsed = parseCString(body.slice(j));
		out.push(parsed[0]);
		j += parsed[1];
	}
	if (out.length === 0) throw new Error("Found STRINGS but no string literals.");
	return out;
}

// Reads the strings from editor text: the STRINGS array of C code if there is
// one, otherwise the plain input format of parseQuickHashGenInput.
function parseStringsFromCode(text) {
	var fromC = parseStringsArrayFromC(text);
	return fromC !== null ? fromC : parseQuickHashGenInput(text);
}

// ===== Shared helpers for CLI and Web UI (non-breaking additions) =====

function computeTableBounds(strings) {
	var minSize = 1;
	while (strings.length > minSize) minSize <<= 1;
	var maxSize = minSize * 8;
	return { minSize: minSize, maxSize: maxSize };
}

function iterationsFor(stringsLength, base) {
	if (typeof base === "undefined") base = 200;
	if (!(base > 0)) base = 200;
	var v = Math.floor(base / Math.max(1, stringsLength));
	return v > 0 ? v : 1;
}

var POINTER_LINE = "\tconst unsigned char* p = (const unsigned char*) s;\n";
var UNUSED_POINTER_LINE = "\t(void) p; /* the hash expression reads no characters */\n";

// Adds or removes UNUSED_POINTER_LINE after the p declaration in C code to match
// whether its hash expression reads p.
function syncUnusedPointerLine(code, cExpression) {
	var at = code.indexOf(POINTER_LINE);
	if (at < 0) return code;
	var after = at + POINTER_LINE.length;
	var has = code.substr(after, UNUSED_POINTER_LINE.length) === UNUSED_POINTER_LINE;
	var wanted = cExpression.indexOf("p[") < 0;
	if (has && !wanted) return code.slice(0, after) + code.slice(after + UNUSED_POINTER_LINE.length);
	if (!has && wanted) return code.slice(0, after) + UNUSED_POINTER_LINE + code.slice(after);
	return code;
}

function makeCTemplate(options) {
	options = options || {};
	var zeroTerminated = !!options.zeroTerminated;
	var functionName = options.functionName || "lookup";
	var header = options.header || "/* Built with QuickHashGen */\n";
	var includeSeed = !!options.includeSeedComment;
	var includeAssert = !!options.includeAssert;
	var seedLine = includeSeed ? "// Seed: ${seed}\n" : "";
	// ${unusedPointer} adds UNUSED_POINTER_LINE when the hash expression reads no
	// characters, so -Wall doesn't warn about the unused p.
	if (zeroTerminated) {
		return (
			header +
			seedLine +
			"static int " +
			functionName +
			"(int n /* string length */, const char* s /* string (zero terminated) */) {\n" +
			"\tstatic const char* STRINGS[${stringCount}] = {\n" +
			"\t\t${stringList}\n" +
			"\t};\n" +
			"\tstatic const int HASH_TABLE[${tableSize}] = {\n" +
			"\t\t${tableData}\n" +
			"\t};\n" +
			POINTER_LINE +
			"${unusedPointer}" +
			(includeAssert ? "\tassert(s[n] == '\\0');\n" : "") +
			"\tif (n < ${minLength} || n > ${maxLength}) return -1;\n" +
			"\tint stringIndex = HASH_TABLE[${hashExpression}];\n" +
			"\treturn (stringIndex >= 0 && strcmp(s, STRINGS[stringIndex]) == 0) ? stringIndex : -1;\n" +
			"}\n"
		);
	} else {
		return (
			header +
			seedLine +
			"static int " +
			functionName +
			"(int n /* string length */, const char* s /* string (zero termination not required) */) {\n" +
			"\tstatic const char* STRINGS[${stringCount}] = {\n" +
			"\t\t${stringList}\n" +
			"\t};\n" +
			"\tstatic const int HASH_TABLE[${tableSize}] = {\n" +
			"\t\t${tableData}\n" +
			"\t};\n" +
			POINTER_LINE +
			"${unusedPointer}" +
			"\t// zero-termination not expected\n" +
			"\tif (n < ${minLength} || n > ${maxLength}) return -1;\n" +
			"\tint stringIndex = HASH_TABLE[${hashExpression}];\n" +
			"\treturn (stringIndex >= 0 && strncmp(s, STRINGS[stringIndex], n) == 0 && STRINGS[stringIndex][n] == 0) ? stringIndex : -1;\n" +
			"}\n"
		);
	}
}

function parseSeedComment(text) {
	var m = /\/\/\s*Seed:\s*(\d+)/.exec(String(text));
	if (!m) return undefined;
	var v = parseInt(m[1], 10);
	return Number.isFinite(v) ? v >>> 0 : undefined;
}

function formatSeedComment(seed) {
	return "// Seed: " + ((seed >>> 0) >>> 0);
}

function findInitializerRange(code, declStart) {
	var eq = code.indexOf("=", declStart);
	if (eq < 0) return null;
	var open = code.indexOf("{", eq);
	if (open < 0) return null;
	var depth = 1,
		k = open + 1;
	while (k < code.length && depth > 0) {
		var ch = code[k++];
		if (ch === "{") depth++;
		else if (ch === "}") depth--;
	}
	if (depth !== 0) return null;
	return { open: open, close: k - 1 };
}

function findMatchingSquare(code, openIndex) {
	if (openIndex < 0 || code[openIndex] !== "[") return -1;
	var depth = 0;
	for (var i = openIndex; i < code.length; ++i) {
		var ch = code[i];
		if (ch === "[") depth++;
		else if (ch === "]") {
			depth--;
			if (depth === 0) return i;
		}
	}
	return -1;
}

function scheduleStep(qh, best, rng, stringsLength, remainingTests) {
	var maxC = best === null ? 32 : best.complexity + 2;
	var complexity = rng.nextInt(maxC) + 1;
	var iters = iterationsFor(stringsLength, 200);
	if (typeof remainingTests === "number") {
		iters = Math.min(iters, Math.max(1, remainingTests | 0));
	}
	var maxCost = best === null ? Infinity : best.cost;
	return qh.search(complexity, iters, maxCost);
}

// Finds the HASH_TABLE declaration with its initializer and the HASH_TABLE[...]
// lookup after it. Returns null unless all three are present.
function findHashTableParts(code) {
	var m = /HASH_TABLE\s*\[[^\]]*\]\s*=\s*\{/.exec(code);
	if (!m) return null;
	var sizeOpen = code.indexOf("[", m.index);
	var sizeClose = code.indexOf("]", sizeOpen);
	var init = findInitializerRange(code, m.index);
	if (!init) return null;
	var use = code.indexOf("HASH_TABLE", init.close);
	var useOpen = use < 0 ? -1 : code.indexOf("[", use);
	if (useOpen < 0 || !/^\s*$/.test(code.slice(use + 10, useOpen))) return null;
	var useClose = findMatchingSquare(code, useOpen);
	if (useClose < 0) return null;
	return { sizeOpen: sizeOpen, sizeClose: sizeClose, init: init, useOpen: useOpen, useClose: useClose };
}

// Update or generate C code using a found solution. If the provided code
// contains a STRINGS array and a HASH_TABLE declaration and lookup, this patches
// the HASH_TABLE size and initializer, the hash expression inside HASH_TABLE[...],
// and refreshes the seed comment. Otherwise it generates a full snippet using
// the provided template options via makeCTemplate.
function updateCCodeWithSolution(code, qh, foundSolution, templateOptions) {
	code = String(code || "");
	var parts = code.indexOf("STRINGS") < 0 ? null : findHashTableParts(code);
	if (parts === null) {
		// Generate complete output from template: patching would have to guess
		// where the table and the lookup go.
		var tpl = makeCTemplate(
			templateOptions || {
				zeroTerminated: true,
				functionName: "lookup",
				header: "/* Built with QuickHashGen */\n",
				includeSeedComment: true,
				includeAssert: false,
			},
		);
		return qh.generateCOutput(tpl, foundSolution);
	}

	// Patch from the end of the code backwards, so the earlier offsets stay valid.
	// 1) The hash expression inside HASH_TABLE[...]
	var cExpr = qh.generateCOutput("${hashExpression}", foundSolution).trim();
	code = code.slice(0, parts.useOpen + 1) + cExpr + code.slice(parts.useClose);

	// 2) The HASH_TABLE initializer body
	var tableBody = numberListToC(foundSolution.table, 16, 0, "\t\t");
	code = code.slice(0, parts.init.open + 1) + "\n\t\t" + tableBody + "\n\t" + code.slice(parts.init.close);

	// 3) The HASH_TABLE size literal
	code = code.slice(0, parts.sizeOpen + 1) + String(foundSolution.table.length) + code.slice(parts.sizeClose);

	// 3b) The "(void) p;" line, present only if the new expression reads no characters
	code = syncUnusedPointerLine(code, cExpr);

	// 4) Update or insert seed comment after the built-with header
	var builtIdx = code.indexOf("/* Built with QuickHashGen");
	if (builtIdx >= 0) {
		var insertPos = code.indexOf("\n", builtIdx);
		insertPos = insertPos < 0 ? code.length : insertPos + 1;
		if (code.substr(insertPos, 8) === "// Seed:") {
			var lineEnd = code.indexOf("\n", insertPos);
			if (lineEnd < 0) lineEnd = code.length;
			code = code.slice(0, insertPos) + formatSeedComment(qh.getSeed()) + code.slice(lineEnd);
		} else {
			code = code.slice(0, insertPos) + formatSeedComment(qh.getSeed()) + "\n" + code.slice(insertPos);
		}
	}

	return code;
}

// Update STRINGS array length literal and the if-guard bounds in an existing C snippet.
// If `strings` is omitted or empty, this function tries to extract strings from `code`.
// Returns the updated code string (or the original if no changes applied).
function updateCCodeMetadata(code, strings) {
	code = String(code || "");
	if (code.indexOf("STRINGS") < 0) return code;

	// Determine string list
	var list = Array.isArray(strings) && strings.length ? strings : parseStringsArrayFromC(code);
	var count = list.length;
	var minLen = Infinity;
	var maxLen = 0;
	for (var i = 0; i < list.length; ++i) {
		var n = list[i].length;
		if (n < minLen) minLen = n;
		if (n > maxLen) maxLen = n;
	}
	if (!isFinite(minLen)) {
		minLen = 0;
		maxLen = 0;
	}

	// 1) Update STRINGS[...] size literal
	var idx = code.indexOf("STRINGS[");
	if (idx >= 0) {
		idx += 8;
		var close = code.indexOf("]", idx);
		if (close >= 0) code = code.slice(0, idx) + String(count) + code.slice(close);
	}

	// 2) Update the if-guard for n range: if (n < X || n > Y)
	var t0 = code.indexOf("if (n < ");
	if (t0 >= 0) {
		var aStart = t0 + 8;
		var aEnd = aStart;
		while (aEnd < code.length && code.charCodeAt(aEnd) >= 48 && code.charCodeAt(aEnd) <= 57) ++aEnd;
		var orIdx = code.indexOf("|| n > ", aEnd);
		if (orIdx >= 0) {
			var bStart = orIdx + 7;
			var bEnd = bStart;
			while (bEnd < code.length && code.charCodeAt(bEnd) >= 48 && code.charCodeAt(bEnd) <= 57) ++bEnd;
			code = code.slice(0, aStart) + String(minLen) + code.slice(aEnd, bStart) + String(maxLen) + code.slice(bEnd);
		}
	}

	return code;
}

// A hash expression found for zero-terminated strings may read p[minLength]
// unguarded, which is the terminator only in that mode. When code is switched
// to "zero termination not required", such an expression would read past the
// string, so this replaces it with a comment that does not compile.
var STALE_EXPRESSION = "/* stale: this hash expression read past the string, so search again */";
function invalidateZeroTerminatedExpression(code, minLength) {
	code = String(code || "");
	var parts = findHashTableParts(code);
	if (parts === null) return code;
	var expr = code.slice(parts.useOpen + 1, parts.useClose);
	var unguarded = expr.replace(/\(\d+ < n \? p\[\d+\] : 0\)/g, "");
	var re = /p\[(\d+)\]/g,
		m;
	while ((m = re.exec(unguarded)) !== null) {
		if (parseInt(m[1], 10) >= minLength) {
			return code.slice(0, parts.useOpen + 1) + STALE_EXPRESSION + code.slice(parts.useClose);
		}
	}
	return code;
}

if (typeof module !== "undefined") {
	module.exports = {
		utf8Encode: utf8Encode,
		parseStringsArrayFromC: parseStringsArrayFromC,
		parseStringsFromCode: parseStringsFromCode,
		invalidateZeroTerminatedExpression: invalidateZeroTerminatedExpression,
		assert: assert,
		XorshiftPRNG2x32: XorshiftPRNG2x32,
		toHex: toHex,
		parseCString: parseCString,
		escapeCString: escapeCString,
		stringListToC: stringListToC,
		numberListToC: numberListToC,
		parseQuickHashGenInput: parseQuickHashGenInput,
		QuickHashGen: QuickHashGen,
		// Shared helpers
		computeTableBounds: computeTableBounds,
		iterationsFor: iterationsFor,
		makeCTemplate: makeCTemplate,
		parseSeedComment: parseSeedComment,
		formatSeedComment: formatSeedComment,
		findInitializerRange: findInitializerRange,
		findMatchingSquare: findMatchingSquare,
		scheduleStep: scheduleStep,
		updateCCodeWithSolution: updateCCodeWithSolution,
		updateCCodeMetadata: updateCCodeMetadata,
	};
}
