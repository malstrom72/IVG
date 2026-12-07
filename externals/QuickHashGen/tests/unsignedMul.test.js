// Generated C must never multiply (or left-shift) two signed ints: the JS
// side wraps at 32 bits (Math.imul), but signed int overflow in C is undefined
// behaviour. This test parses the generated C hash expressions with C operator
// precedence and checks the type of every product. No C compiler is needed.
const assert = require("assert");
const path = require("path");
const core = require(path.join(__dirname, "..", "QuickHashGenCore.js"));

// Parses the subset of C that the generator emits and returns the list of
// operators that were applied to signed int operands where that is unsafe.
function findSignedOps(expr) {
	const src = expr.replace(/\(\d+ < n \? p\[\d+\] : 0\)/g, "q");
	const tokens = src.match(/\d+u?|<<|>>|p\[\d+\]|[nq()*+\-^&]/g) || [];
	assert.strictEqual(tokens.join(""), src.replace(/\s+/g, ""), "unexpected token in " + expr);
	const PREC = { "*": 10, "+": 9, "-": 9, "<<": 8, ">>": 8, "&": 5, "^": 4 };
	const bad = [];
	let pos = 0;
	function primary() {
		const t = tokens[pos++];
		if (t === "(") {
			const r = binary(0);
			assert.strictEqual(tokens[pos++], ")", "missing ) in " + expr);
			return r;
		}
		if (/^\d+u$/.test(t)) return "unsigned";
		if (/^\d+$/.test(t) || t === "n" || t === "q" || /^p\[/.test(t)) return "int";
		throw new Error("unexpected token " + t + " in " + expr);
	}
	function binary(minPrec) {
		let left = primary();
		while (pos < tokens.length && PREC[tokens[pos]] !== undefined && PREC[tokens[pos]] >= minPrec) {
			const op = tokens[pos++];
			const right = binary(PREC[op] + 1);
			if (op === "<<" || op === ">>") {
				if (op === "<<" && left === "int") bad.push(op);
			} else {
				if (op === "*" && left === "int" && right === "int") bad.push(op);
				left = left === "unsigned" || right === "unsigned" ? "unsigned" : "int";
			}
		}
		return left;
	}
	binary(0);
	assert.strictEqual(pos, tokens.length, "trailing tokens in " + expr);
	return bad;
}

// The parser itself must see C precedence and regrouping.
assert.deepStrictEqual(findSignedOps("(p[0] * p[1]) & 3u"), ["*"]);
assert.deepStrictEqual(findSignedOps("(p[0] * p[1] * p[2] * p[3] * 5u) & 3u"), ["*", "*", "*"]);
assert.deepStrictEqual(findSignedOps("(0u + p[5] * p[4] << 3) & 3u"), ["*"]);
assert.deepStrictEqual(findSignedOps("((0u + p[0]) * p[1] * (7 < n ? p[7] : 0) * n) & 3u"), []);
assert.deepStrictEqual(findSignedOps("(p[0] * 5u * p[1] - n * 3u) & 3u"), []);

const strings = ["a".repeat(8), "b".repeat(40)];
const TABLE = 1024;
const gen = new core.QuickHashGen(strings, 2, TABLE, true, true, true, false, false, 1);
const rnd = new core.XorshiftPRNG2x32(12345, 678);
let products = 0;
for (let i = 0; i < 20000; ++i) {
	const solution = {
		complexity: 2 + rnd.nextInt(40),
		prng: new core.XorshiftPRNG2x32(rnd.nextInt32() >>> 0, rnd.nextInt32() >>> 0),
		table: new Array(TABLE),
	};
	const expr = gen.generateCExpression(solution);
	products += (expr.match(/\*/g) || []).length;
	const bad = findSignedOps(expr);
	assert.deepStrictEqual(bad, [], "signed int " + bad.join(", ") + " in generated C: " + expr);
}
assert(products > 10000, "expected the sample to contain many products");

console.log("unsigned multiplication test passed (" + products + " products checked)");
