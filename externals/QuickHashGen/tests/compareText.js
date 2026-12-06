// usage: node compareText.js <a> <b>
// Exits with 1 if the two text files differ, ignoring CRLF vs LF line endings
// (golden files are checked out with CRLF where git autocrlf is on).
const fs = require("fs");

const [a, b] = process.argv.slice(2).map((f) => fs.readFileSync(f, "utf8").replace(/\r\n/g, "\n"));
if (a !== b) {
	console.error("Files differ: " + process.argv[2] + " vs " + process.argv[3]);
	process.exit(1);
}
