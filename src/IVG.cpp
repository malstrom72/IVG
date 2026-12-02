/**
	IVG is released under the BSD 2-Clause License.
	
	Copyright (c) 2013-2025, Magnus Lidström
	
	Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
	following conditions are met:
	
	1. Redistributions of source code must retain the above copyright notice, this list of conditions and the following
	disclaimer.
	
	2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following
	disclaimer in the documentation and/or other materials provided with the distribution.
	
	THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
	INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
	DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
	SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
	SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
	WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
	OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
**/

#include <algorithm>
#include <iostream>
#include <cstring>
#include <locale>
#include <cmath>
#include "IVG.h"

namespace IVG {

// Undefine horrible, horrible Microsoft macros.
#undef min
#undef max

using namespace std;
using namespace IMPD;
using namespace NuXPixels;

using NuXPixels::PI;
using NuXPixels::PI2;
using IMPD::WideChar;
using IMPD::UniChar;

const double DEGREES = PI2 / 360.0;
const double MIN_CURVE_QUALITY = 0.001;
const double MAX_CURVE_QUALITY = 100.0;
const double COORDINATE_LIMIT = 1000000.0;


void checkBounds(const IntRect& bounds) {
	if (bounds.left < -32768 || bounds.left > 32767) {
		Interpreter::throwRunTimeError(String("\"bounds\" left \"")
				+ Interpreter::toString(bounds.left) + "\" out of range [-32768..32767].");
	}
	if (bounds.top < -32768 || bounds.top > 32767) {
		Interpreter::throwRunTimeError(String("\"bounds\" top \"")
				+ Interpreter::toString(bounds.top) + "\" out of range [-32768..32767].");
	}
	if (bounds.width < 1 || bounds.width > 32767) {
		Interpreter::throwRunTimeError(String("\"bounds\" width \"")
				+ Interpreter::toString(bounds.width) + "\" out of range [1..32767].");
	}
	if (bounds.height < 1 || bounds.height > 32767) {
		Interpreter::throwRunTimeError(String("\"bounds\" height \"")
				+ Interpreter::toString(bounds.height) + "\" out of range [1..32767].");
	}
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
	// Fuzz builds only (tools/buildIVGFuzz): canvases, images and patterns up to the full 32767 x 32767 are legal, but
	// would be reported as out of memory, so they are capped at 16M pixels.
	const int FUZZ_BOUNDS_PIXEL_LIMIT = 1 << 24;
	if (bounds.width * bounds.height > FUZZ_BOUNDS_PIXEL_LIMIT) {
		Interpreter::throwRunTimeError(String("\"bounds\" area \"")
				+ Interpreter::toString(bounds.width * bounds.height) + "\" out of range [1.." + Interpreter::toString(FUZZ_BOUNDS_PIXEL_LIMIT) + "].");
	}
#endif
}

void checkTextureTransformation(const AffineTransformation& xf, const char* what) {
	// Texture works in int and 32.32 fixed point, both ways, so the transformation must stay well inside those ranges.
	if (!(fabs(xf.matrix[0][2]) < (1 << 29) && fabs(xf.matrix[1][2]) < (1 << 29))) {
		Interpreter::throwRunTimeError(String(what) + " coordinates out of range.");
	}
	AffineTransformation inverse = xf;
	if (inverse.invert()) {
		for (int i = 0; i < 2; ++i) {
			if (!(fabs(inverse.matrix[i][0]) < (1 << 14) && fabs(inverse.matrix[i][1]) < (1 << 14)
					&& fabs(inverse.matrix[i][2]) < (1 << 29))) {
				Interpreter::throwRunTimeError(String(what) + " scale out of range.");
			}
		}
	}
}

/* --- IVGBudget --- */

IVGBudget::IVGBudget(double characters, double statements, double pathSegments, double pixels)
		: IMPDBudget(characters, statements), pathSegmentsLeft(pathSegments), pixelsLeft(pixels) { }

void IVGBudget::chargePathSegments(double count) {
	pathSegmentsLeft -= count;
	if (pathSegmentsLeft < 0.0) {
		Interpreter::throwRunTimeError("Path segment budget exceeded.");
	}
}

void IVGBudget::chargePixels(double count) {
	pixelsLeft -= count;
	if (pixelsLeft < 0.0) {
		Interpreter::throwRunTimeError("Pixel budget exceeded.");
	}
}

// Clamped to [0, INT_MAX], which also fits a 32-bit size_type, so the conversion is always defined.
Path::size_type IVGBudget::calcPathSegmentLimit() const {
	return static_cast<Path::size_type>(max(0.0, min(pathSegmentsLeft, 2147483647.0)));
}

// For paths built up to a limit: the builders stop once past it, so a path this large is refused before it is used.
static void checkPathSize(Path::size_type size, Path::size_type maxSize) {
	if (size > maxSize) {
		Interpreter::throwRunTimeError("Path segment budget exceeded.");
	}
}

/*
	Applies the `checkBounds` limits while the rectangle is still `double`, before the conversion to `int`.
*/
void checkBoundsBeforeScaling(double left, double top, double width, double height) {
	if (!isfinite(left) || !isfinite(top) || !isfinite(width) || !isfinite(height)) {
		Interpreter::throwRunTimeError("Rescaled \"bounds\" out of range.");
	}
	if (left < -32768.0 || left > 32767.0) {
		Interpreter::throwRunTimeError(String("Rescaled \"bounds\" left \"")
				+ Interpreter::toString(left) + "\" out of range [-32768..32767].");
	}
	if (top < -32768.0 || top > 32767.0) {
		Interpreter::throwRunTimeError(String("Rescaled \"bounds\" top \"")
				+ Interpreter::toString(top) + "\" out of range [-32768..32767].");
	}
	if (width < 1.0 || width > 32767.0) {
		Interpreter::throwRunTimeError(String("Rescaled \"bounds\" width \"")
				+ Interpreter::toString(width) + "\" out of range [1..32767].");
	}
	if (height < 1.0 || height > 32767.0) {
		Interpreter::throwRunTimeError(String("Rescaled \"bounds\" height \"")
				+ Interpreter::toString(height) + "\" out of range [1..32767].");
	}
}

static StringIt eatSpace(StringIt p, const StringIt& e) {
	while (p != e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
		++p;
	}
	return p;
}

static StringIt eatSpaceAndComma(StringIt p, const StringIt& e) {
	p = eatSpace(p, e);
	if (p != e && *p == ',') {
		p = eatSpace(p + 1, e);
	}
	return p;
}

static Vertex toAbsoluteVertex(const Path& path, bool sourceIsRelative, const Vertex& sourceVertex) {
	if (!sourceIsRelative) {
		return sourceVertex;
	}
	else {
		Vertex pos(path.getPosition());
		return Vertex(pos.x + sourceVertex.x, pos.y + sourceVertex.y);
	}
}

/*
	Parses an SVG arc `large-arc-flag` or `sweep-flag`, which the SVG grammar defines as a single `0` or `1`
	character. Advances `p` on success and leaves it untouched otherwise.
*/
static bool parseFlag(StringIt& p, const StringIt& e, bool& v) {
	assert(p <= e);
	if (p == e || (*p != '0' && *p != '1')) {
		return false;
	}
	v = (*p == '1');
	++p;
	return true;
}

static bool parseSingleCoordinate(StringIt& p, const StringIt& e, double& v) {
	assert(p <= e);
	StringIt q = Interpreter::parseDouble(p, e, v);
	if (q == p || !isfinite(v) || fabs(v) > COORDINATE_LIMIT) {
		return false;
	}
	p = q;
	return true;
}

static bool parseCoordinatePair(StringIt& p, const StringIt& e, Vertex& vertex, bool acceptLeadingComma) {
	StringIt q = (acceptLeadingComma ? eatSpaceAndComma(p, e) : eatSpace(p, e));
	if (!parseSingleCoordinate(q, e, vertex.x)) {
		return false;
	}
	q = eatSpaceAndComma(q, e);
	if (!parseSingleCoordinate(q, e, vertex.y)) {
		return false;
	}
	p = q;
	return true;
}

static int parseNumberList(const Interpreter& impd, const StringRange& r, double numbers[], int minElems, int maxElems) {
	StringVector elems;
	int count = impd.parseList(r, elems, true, false, minElems, maxElems);
	for (int i = 0; i < count; ++i) {
		numbers[i] = impd.toDouble(elems[i]);
	}
	return count;
}

static Mask8::Pixel parseOpacity(const Interpreter& impd, const StringRange& r) {
	unsigned int i;
	if (r.e != r.b && *r.b == '#') {
		StringIt p = Interpreter::parseHex(r.b + 1, r.e, i);
		// `parseHex` stops at the first non-hex character, so the end must be reached for the value to be valid.
		if (p != r.e || p - (r.b + 1) != 2) {
			impd.throwBadSyntax(String("Invalid opacity \"") + String(r.b + 1, r.e) + "\".");
		}
	} else {
		double d = impd.toDouble(r);
		if (d < 0.0 || d > 1.0) {
			impd.throwRunTimeError(String("Opacity \"") + impd.toString(d) + "\" out of range [0..1].");
		}
		i = min(static_cast<int>(d * 256), 255);
	}
	assert(0 <= i && i < 256);
	return static_cast<Mask8::Pixel>(i);
}

static void appendArcSegment(const Vertex& startPos, const Vertex& endPos, double rx, double ry, double xAxisRotation
		, bool sweepCW, bool largeArc, double curveQuality, Path& path) {
	rx = fabs(rx);
	ry = fabs(ry);
	if (rx < EPSILON || ry < EPSILON) {
		return;
	}
	Vertex s(startPos);
	Vertex e(endPos);
	AffineTransformation affineReverse;
	if (xAxisRotation != 0.0) {
		affineReverse = AffineTransformation().rotate(xAxisRotation * DEGREES);
		AffineTransformation affineForward = affineReverse;
		const bool success = affineForward.invert();
		(void)success;
		assert(success);
		s = affineForward.transform(s);
		e = affineForward.transform(e);
	}
	const double dx = e.x - s.x;
	const double dy = e.y - s.y;
	if (fabs(dx) < EPSILON && fabs(dy) < EPSILON) {
		return;
	}
	const double largeArcSign = (largeArc ? 1.0 : -1.0);
	const double sweepSign = (sweepCW ? largeArcSign : -largeArcSign);
	const double aspectRatio = rx / ry;
	if (!isfinite(aspectRatio)) {
		Interpreter::throwRunTimeError("Ellipse aspect ratio out of range (0..1000000).");
	}
	if (!(aspectRatio > EPSILON && aspectRatio < 1e6)) {
		Interpreter::throwRunTimeError(String("Ellipse aspect ratio \"")
				+ Interpreter::toString(aspectRatio) + "\" out of range (0..1000000).");
	}
	const double l = dx * dx + (aspectRatio * dy) * (aspectRatio * dy);
	const double b = max(4.0 * rx * rx / l - 1.0, 0.0);
	const double a = sweepSign * sqrt(b * 0.25);
	const double centerX = s.x + dx * 0.5 + a * dy * aspectRatio;
	const double centerY = s.y + dy * 0.5 - a * dx / aspectRatio;
	const double sweepRadians = sweepSign * (largeArcSign * PI + PI - acos((b - 1.0) / (1.0 + b)));
	if (xAxisRotation != 0.0) {
		Path tempPath;
		tempPath.lineTo(s.x, s.y);
		tempPath.arcSweep(centerX, centerY, sweepRadians, rx, ry, curveQuality);
		tempPath.transform(affineReverse);
		path.append(tempPath);
	} else {
		path.arcSweep(centerX, centerY, sweepRadians, rx, ry, curveQuality);
	}
}

/*
	Stops early, with what it has built so far, once the path holds more than maxSize instructions, so that a long
	svg string cannot build a huge path before an IVGBudget sees it. The caller then charges the path, which
	fails. Every command and every implicit repeat of one checks first, so the overshoot is one curve or arc at most.
*/
static bool buildPathFromSVG(const String& svgSource, double curveQuality, Path& path, const char*& errorString
		, Path::size_type maxSize) {
	assert(curveQuality > 0.0);
	StringIt p = svgSource.begin();
	StringIt e = svgSource.end();
	Vertex quadraticReflectionPoint;
	Vertex cubicReflectionPoint;

	p = eatSpace(p, e);
	if (p == e) {
		return true;
	}
	if (*p != 'M' && *p != 'm') {
		errorString = "SVG path must begin with 'M'";
		return false;
	}

	while (p != e && path.size() <= maxSize) {
		p = eatSpace(p, e);
		if (p != e) {
			Char c = *p++;
			const bool isRelative = (c >= 'a' && c <= 'z');
			c = (isRelative ? c - ('a' - 'A') : c);
			if (c != 'T') {
				quadraticReflectionPoint = Vertex(0.0, 0.0);
			}
			if (c != 'S') {
				cubicReflectionPoint = Vertex(0.0, 0.0);
			}
			bool first = true;
			switch (c) {
				case 'M': {
					Vertex v;
					if (!parseCoordinatePair(p, e, v, false)) {
						errorString = "Invalid M syntax in svg path data";
						return false;
					}
					v = toAbsoluteVertex(path, isRelative, v);
					path.moveTo(v.x, v.y);
					while (path.size() <= maxSize && parseCoordinatePair(p, e, v, true)) {
						v = toAbsoluteVertex(path, isRelative, v);
						path.lineTo(v.x, v.y);
					}
					break;
				}
				
				case 'L': {
					Vertex v;
					if (!parseCoordinatePair(p, e, v, false)) {
						errorString = "Invalid L syntax in svg path data";
						return false;
					}
					do {
						v = toAbsoluteVertex(path, isRelative, v);
						path.lineTo(v.x, v.y);
					} while (path.size() <= maxSize && parseCoordinatePair(p, e, v, true));
					break;
				}

				case 'H': case 'V': { // FIX : is H and V without arguments allowed here?
					Vertex pos(path.getPosition());
					double v;
					StringIt q = eatSpace(p, e);
					while (path.size() <= maxSize && parseSingleCoordinate(q, e, v)) {
						p = q;
						if (c == 'H') {
							if (isRelative) {
								pos.x += v;
							}
							else {
								pos.x = v;
							}
						} else {
							if (isRelative) {
								pos.y += v;
							}
							else {
								pos.y = v;
							}
						}
						path.lineTo(pos.x, pos.y);
						q = eatSpaceAndComma(p, e);
					}
					break;
				}

				case 'C': { // FIX : is C without arguments allowed here?
					Vertex bcp;
					Vertex ecp;
					Vertex v;
					StringIt q = p;
					while (path.size() <= maxSize && parseCoordinatePair(q, e, bcp, !first)
							&& parseCoordinatePair(q, e, ecp, true)
							&& parseCoordinatePair(q, e, v, true)) {
						first = false;
						p = q;
						bcp = toAbsoluteVertex(path, isRelative, bcp);
						ecp = toAbsoluteVertex(path, isRelative, ecp);
						v = toAbsoluteVertex(path, isRelative, v);
						cubicReflectionPoint = Vertex(v.x - ecp.x, v.y - ecp.y);
						path.cubicTo(bcp.x, bcp.y, ecp.x, ecp.y, v.x, v.y, curveQuality);
					}
					break;
				}

				case 'S': { // FIX : is S without arguments allowed here?
					Vertex ecp;
					Vertex v;
					StringIt q = p;
					while (path.size() <= maxSize && parseCoordinatePair(q, e, ecp, !first)
							&& parseCoordinatePair(q, e, v, true)) {
						first = false;
						p = q;
						Vertex pos(path.getPosition());
						Vertex bcp(pos.x + cubicReflectionPoint.x, pos.y + cubicReflectionPoint.y);
						ecp = toAbsoluteVertex(path, isRelative, ecp);
						v = toAbsoluteVertex(path, isRelative, v);
						cubicReflectionPoint = Vertex(v.x - ecp.x, v.y - ecp.y);
						path.cubicTo(bcp.x, bcp.y, ecp.x, ecp.y, v.x, v.y, curveQuality);
					}
					break;
				}

				case 'Q': { // FIX : is Q without arguments allowed here?
					Vertex cp;
					Vertex v;
					StringIt q = p;
					while (path.size() <= maxSize && parseCoordinatePair(q, e, cp, !first)
							&& parseCoordinatePair(q, e, v, true)) {
						first = false;
						p = q;
						cp = toAbsoluteVertex(path, isRelative, cp);
						v = toAbsoluteVertex(path, isRelative, v);
						quadraticReflectionPoint = Vertex(v.x - cp.x, v.y - cp.y);
						path.quadraticTo(cp.x, cp.y, v.x, v.y, curveQuality);
					}
					break;
				}

				case 'T': { // FIX : is T without arguments allowed here?
					Vertex v;
					StringIt q = p;
					while (path.size() <= maxSize && parseCoordinatePair(q, e, v, !first)) {
						first = false;
						p = q;
						Vertex pos(path.getPosition());
						Vertex cp(pos.x + quadraticReflectionPoint.x, pos.y + quadraticReflectionPoint.y);
						v = toAbsoluteVertex(path, isRelative, v);
						quadraticReflectionPoint = Vertex(v.x - cp.x, v.y - cp.y);
						path.quadraticTo(cp.x, cp.y, v.x, v.y, curveQuality);
					}
					break;
				}
				
				case 'A': { // FIX : is A without arguments allowed here?
					Vertex radii;
					double xAxisRotation;
					bool largeArcFlag;
					bool sweepFlag;
					Vertex v;
					StringIt q = p;
					while (path.size() <= maxSize && parseCoordinatePair(q, e, radii, !first)
							&& ((void)(q = eatSpaceAndComma(q, e)), parseSingleCoordinate(q, e, xAxisRotation))
							&& ((void)(q = eatSpaceAndComma(q, e)), parseFlag(q, e, largeArcFlag))
							&& ((void)(q = eatSpaceAndComma(q, e)), parseFlag(q, e, sweepFlag))
							&& parseCoordinatePair(q, e, v, true)) {
						first = false;
						p = q;
						v = toAbsoluteVertex(path, isRelative, v);
						appendArcSegment(path.getPosition(), v, radii.x, radii.y, xAxisRotation
								, sweepFlag, largeArcFlag, curveQuality, path);
						path.lineTo(v.x, v.y);
					}
					break;
				}
				
				case 'Z': path.close(); break;
				
				default: {
					errorString = "Invalid command in svg path data";
					return false;
				}
			}
		}
	}
	return true;
}

bool buildPathFromSVG(const String& svgSource, double curveQuality, Path& path, const char*& errorString) {
	return buildPathFromSVG(svgSource, curveQuality, path, errorString, static_cast<Path::size_type>(-1));
}

static bool buildPathForString(const UniString& string, const std::vector<const Font*>& fonts, double size
		, const AffineTransformation& glyphTransform, double letterSpacing, double curveQuality, Path& path
		, double& advance, const char*& errorString, UniChar lastCharacter, Path::size_type maxSize);

/* --- MaskMakerCanvas --- */

MaskMakerCanvas::MaskMakerCanvas(const IntRect& bounds) : mask8RLE(new RLERaster<Mask8>(bounds)) { }

void MaskMakerCanvas::parsePaint(Interpreter& impd, IVGExecutor& executor, Context& context, ArgumentsContainer& args
		, Paint& paint) const {
	parsePaintOfType<Mask8>(impd, executor, context, args, paint);
}

void MaskMakerCanvas::blendWithARGB32(const Renderer<ARGB32>& source) {
	(*mask8RLE) |= Converter<ARGB32, Mask8>(source);
}

void MaskMakerCanvas::blendWithMask8(const Renderer<Mask8>& source) { (*mask8RLE) |= source; }

void MaskMakerCanvas::defineBounds(const IntRect& newBounds) {
	(void)newBounds;
	Interpreter::throwRunTimeError("Cannot declare \"bounds\" for a mask.");
}

IntRect MaskMakerCanvas::getBounds() const { return mask8RLE->calcBounds(); }

RLERaster<Mask8>* MaskMakerCanvas::finish() {
	return mask8RLE.release();
}

/* --- Options --- */

void Options::setGamma(double newGamma) {
	assert(0.0 < gamma);
	if (gamma != newGamma) {
		gamma = newGamma;
		gammaTable = ((fabs(gamma - 1.0) < 0.0001) ? 0 : new GammaTable(gamma));
	}
}

/* --- CombinedMask --- */

class CombinedMask {
	public:		CombinedMask(const Renderer<Mask8>& region, const Renderer<Mask8>* mask, const GammaTable* gammaTable)
						: output(&region) {
					if (gammaTable != 0) {
						lookup.reset(new Lookup<Mask8, LookupTable<Mask8> > (*output, *gammaTable));
						output = lookup.get();
					}
					if (mask != 0) {
						multiplier.reset(new Multiplier<Mask8, Mask8>(*output, *mask));
						output = multiplier.get();
					}
				}
	public:		operator const Renderer<Mask8>&() const { return *output; }
	protected:	const Renderer<Mask8>* output;
	protected:	std::unique_ptr< Lookup<Mask8, LookupTable<Mask8> > > lookup;
	protected:	std::unique_ptr< Multiplier<Mask8, Mask8> > multiplier;
};

/* --- Colors --- */

/*
	Generated by https://github.com/malstrom72/QuickHashGen from STRINGS, one per line:
	node QuickHashGenCLI.node.js --seed 1
*/
static int findStandardColorName(size_t n /* string length */, const char* s /* zero-terminated string */) {
	static const char* STRINGS[17] = {
		"none", "aqua", "black", "blue", "fuchsia", "gray", "green", "lime", "maroon",
		"navy", "olive", "purple", "red", "silver", "teal", "white", "yellow"
	};
	static const int HASH_TABLE[32] = {
		-1, -1, -1, 5, 14, 1, 4, 15, -1, 16, 9, 13, -1, -1, 2, -1,
		11, 8, 12, 6, -1, -1, 3, 10, 7, -1, 0, -1, -1, -1, -1, -1
	};
	const unsigned char* p = (const unsigned char*) s;
	if (n < 3 || n > 7) {
		return -1;
	}
	int stringIndex = HASH_TABLE[((0u + p[3]) << 2 ^ p[0]) & 31u];
	return (stringIndex >= 0 && strcmp(s, STRINGS[stringIndex]) == 0) ? stringIndex : -1;
}

template<class PIXEL_TYPE> typename PIXEL_TYPE::Pixel parseColor(Interpreter& impd, const StringRange& r);

template<> Mask8::Pixel parseColor<Mask8>(Interpreter& impd, const StringRange& r) { return parseOpacity(impd, r); }

static bool parseNumericColor(Interpreter& impd, const StringRange& r, ARGB32::Pixel& argb) {
	StringIt p = r.b;
	
	if (r.e - p >= 5 && r.e[-1] == ')') {
		p += 4;
		String s(Interpreter::toLower(StringRange(r.b, p)));
		bool isRGB = (s == "rgb(");
		if (isRGB || s == "hsv(") {
			double n[4];
			int count = parseNumberList(impd, StringRange(p, r.e - 1), n, 3, 4);
			for (int i = 0; i < count; ++i) {
				if (n[i] < 0.0 || n[i] > 1.0) {
					impd.throwRunTimeError(String(isRGB ? "RGB" : "HSV") + " value #" + impd.toString(i + 1)
							+ String(" \"") + impd.toString(n[i]) + "\" out of range [0..1].");
				}
			}
			assert(count == 3 || count == 4);
			if (isRGB) {
				unsigned char c[4];
				for (int i = 0; i < count; ++i) {
					c[i] = min(static_cast<int>(n[i] * 256), 255);
				}
				unsigned int i = 0xFF000000 | (c[0] << 16) | (c[1] << 8) | (c[2] << 0);
				argb = (count == 4 ? ARGB32::multiply(i, c[3]) : i);
			} else {
				argb = ARGB32::fromFloatHSV(n[0], n[1], n[2], (count == 4 ? n[3] : 1.0));
			}
			return true;
		}
	}
	return false;
}

template<> ARGB32::Pixel parseColor<ARGB32>(Interpreter& impd, const StringRange& r) {
	ARGB32::Pixel argb;
	if (r.e != r.b && *r.b == '#') {
		unsigned int i;
		StringIt p = Interpreter::parseHex(r.b + 1, r.e, i);
		// `parseHex` stops at the first non-hex character, so the end must be reached for the value to be valid.
		const ptrdiff_t digits = (p == r.e ? p - (r.b + 1) : -1);
		if (digits != 6 && digits != 8) {
			impd.throwBadSyntax(String("Invalid color value \"") + String(r.b + 1, r.e) + "\".");
		}
		if (digits == 8 && !ARGB32::isValid(i)) {
			impd.throwBadSyntax(String("Invalid pre-multiplied alpha color \"") + String(r.b + 1, r.e) + "\".");
		}
		return (digits == 6 ? 0xFF000000 | i : i);
	} else if (parseNumericColor(impd, r, argb)) {
		return argb;
	} else {
		static const ARGB32::Pixel STANDARD_COLORS[17] = {
			0, 0xFF00FFFF, 0xFF000000, 0xFF0000FF, 0xFFFF00FF
			, 0xFF808080, 0xFF008000, 0xFF00FF00, 0xFF800000
			, 0xFF000080, 0xFF808000, 0xFF800080, 0xFFFF0000
			, 0xFFC0C0C0, 0xFF008080, 0xFFFFFFFF, 0xFFFFFF00
		};
		int i = findStandardColorName(IMPD::lossless_cast<int>(r.e - r.b), impd.toLower(r).c_str());
		assert(i < 17);
		if (i < 0) {
			impd.throwBadSyntax(String("Invalid color name \"") + String(r.b, r.e) + "\".");
		}
		return STANDARD_COLORS[i];
	}
}

ARGB32::Pixel parseColor(const String& color) {
	class DummyExecutor : public Executor {
		public:		virtual bool format(Interpreter&, const FormatInfo&) { return false; }
		public:		virtual bool execute(Interpreter&, const String&, const String&) { return true; }
		public:		virtual bool progress(Interpreter&, int) { return true; }
		public:		virtual bool load(Interpreter&, const WideString&, String&) { return false; }
		public:		virtual void trace(Interpreter&, const WideString&) { }
		public:		virtual bool meta(Interpreter&, const String&, const String&) { return false; }
	};
	DummyExecutor executor;
	STLMapVariables vars;
	FormatInfo formatInfo;	// Standalone helper runs in its own format scope.
	IMPDBudget budget;
	Interpreter impd(executor, vars, formatInfo, budget);
	return parseColor<ARGB32>(impd, color);
}

/* --- Transforms --- */

enum TransformType {
	MATRIX_TRANSFORM, SCALE_TRANSFORM, ROTATE_TRANSFORM, OFFSET_TRANSFORM, SHEAR_TRANSFORM
};

/*
	Generated by https://github.com/malstrom72/QuickHashGen from STRINGS, one per line:
	node QuickHashGenCLI.node.js --seed 1
*/
static int findTransformType(size_t n /* string length */, const char* s /* zero-terminated string */) {
	static const char* STRINGS[5] = {
		"matrix", "scale", "rotate", "offset", "shear"
	};
	static const int HASH_TABLE[8] = {
		4, 0, -1, 1, -1, -1, 3, 2
	};
	const unsigned char* p = (const unsigned char*) s;
	if (n < 5 || n > 6) {
		return -1;
	}
	int stringIndex = HASH_TABLE[(p[1]) & 7u];
	return (stringIndex >= 0 && strcmp(s, STRINGS[stringIndex]) == 0) ? stringIndex : -1;
}

enum PathInstructionType {
	PATH_MOVE_TO_INSTRUCTION, PATH_LINE_TO_INSTRUCTION, PATH_BEZIER_TO_INSTRUCTION, PATH_ARC_TO_INSTRUCTION,
	PATH_ARC_SWEEP_INSTRUCTION, PATH_ARC_MOVE_INSTRUCTION, PATH_LINE_INSTRUCTION, PATH_RECT_INSTRUCTION,
	PATH_ELLIPSE_INSTRUCTION, PATH_STAR_INSTRUCTION, PATH_POLYGON_INSTRUCTION, PATH_TEXT_INSTRUCTION,
	PATH_ANCHOR_INSTRUCTION, PATH_CURSOR_INSTRUCTION, PATH_PATH_INSTRUCTION, PATH_CLOSE_INSTRUCTION,
	PATH_MOVE_ANGLE_INSTRUCTION, PATH_LINE_ANGLE_INSTRUCTION
};

/*
	Generated by https://github.com/malstrom72/QuickHashGen from STRINGS, one per line:
	node QuickHashGenCLI.node.js --seed 903145365
*/
static int findPathInstructionType(int n /* string length */, const char* s /* string (zero terminated) */) {
	static const char* STRINGS[18] = {
		"move-to", "line-to", "bezier-to", "arc-to", "arc-sweep", "arc-move", "line",
		"rect", "ellipse", "star", "polygon", "text", "anchor", "cursor", "path",
		"close", "move-angle", "line-angle"
	};
	static const int HASH_TABLE[64] = {
		-1, 15, -1, -1, 5, -1, 13, -1, 12, 4, -1, -1, -1, -1, 8, 3,
		10, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
		-1, -1, -1, -1, -1, -1, -1, -1, 6, -1, -1, -1, 14, -1, 7, 9,
		11, -1, -1, -1, -1, -1, 16, 17, -1, 0, 1, -1, -1, -1, 2, -1
	};
	const unsigned char* p = (const unsigned char*) s;
	assert(s[n] == '\0');
	if (n < 4 || n > 10) {
		return -1;
	}
	int stringIndex = HASH_TABLE[((p[4] ^ p[0]) - n) & 63u];
	return (stringIndex >= 0 && strcmp(s, STRINGS[stringIndex]) == 0) ? stringIndex : -1;
}

/*
	Throws unless every element of `xf` is finite. Concatenating huge transforms can overflow to infinity and then to NaN
	(infinity minus infinity in a rotation), which nothing further on can handle.
*/
static AffineTransformation checkTransformation(const AffineTransformation& xf) {
	for (int i = 0; i < 2; ++i) {
		for (int j = 0; j < 3; ++j) {
			if (!isfinite(xf.matrix[i][j])) {
				Interpreter::throwRunTimeError("Transformation out of range.");
			}
		}
	}
	return xf;
}

static AffineTransformation parseSingleTransformation(Interpreter& impd, TransformType transformType, ArgumentsContainer& arguments) {
	double numbers[6];
	double anchor[2];
	const String* anchorArg = (transformType != OFFSET_TRANSFORM ? arguments.fetchOptional("anchor") : 0);
	AffineTransformation xf = AffineTransformation();
	if (anchorArg != 0) {
		parseNumberList(impd, *anchorArg, anchor, 2, 2);
		xf = xf.translate(-anchor[0], -anchor[1]);
	}
	const String& firstArg = arguments.fetchRequired(0);
	switch (transformType) {
		case MATRIX_TRANSFORM: { // matrix
			parseNumberList(impd, firstArg, numbers, 6, 6);
			xf = xf.transform(AffineTransformation(numbers[0], numbers[2], numbers[4], numbers[1], numbers[3], numbers[5]));
			break;
		}
		
		case SCALE_TRANSFORM: { // scale
			int count = parseNumberList(impd, firstArg, numbers, 1, 2);
			xf = (count == 1 ? xf.scale(numbers[0]) : xf.scale(numbers[0], numbers[1]));
			break;
		}

		case ROTATE_TRANSFORM: { // rotate
			parseNumberList(impd, firstArg, numbers, 1, 1);
			xf = xf.rotate(numbers[0] * DEGREES);
			break;
		}

		case OFFSET_TRANSFORM: { // offset
			parseNumberList(impd, firstArg, numbers, 2, 2);
			xf = xf.translate(numbers[0], numbers[1]);
			break;
		}

		case SHEAR_TRANSFORM: { // shear
			parseNumberList(impd, firstArg, numbers, 2, 2);
			xf = xf.shear(numbers[0], numbers[1]);
			break;
		}
	}
	if (anchorArg != 0) {
		xf = xf.translate(anchor[0], anchor[1]);
	}
	return xf;
}

class TransformationExecutor : public Executor {
	public:		TransformationExecutor(Executor& parentExecutor) : parentExecutor(parentExecutor) { };
	public:		virtual bool format(Interpreter& impd, const FormatInfo& formatInfo) {
					(void)impd;
					(void)formatInfo;
					return false;
				}
	public:		virtual bool execute(Interpreter& impd, const String& instruction, const String& arguments) {
					const int foundTransform = findTransformType(IMPD::lossless_cast<int>(instruction.size()), instruction.c_str());
					if (foundTransform < 0) {
						return false;
					}
					ArgumentsContainer args(ArgumentsContainer::parse(impd, arguments));
					AffineTransformation thisXF = parseSingleTransformation(impd, static_cast<TransformType>(foundTransform), args);
					args.throwIfAnyUnfetched();
					xf = checkTransformation(thisXF.transform(xf));
					return true;
				}
	public:		virtual void trace(Interpreter& impd, const WideString& s) { parentExecutor.trace(impd, s); }
	public:		virtual bool progress(Interpreter& impd, int maxStatementsLeft) { return parentExecutor.progress(impd, maxStatementsLeft); }
	public:		virtual bool load(Interpreter& impd, const WideString& filename, String& contents) { return parentExecutor.load(impd, filename, contents); }
	public:		virtual bool meta(Interpreter& interpreter, const String& key, const String& arguments) {
					(void)interpreter;
					(void)key;
					(void)arguments;
					return false;
				}
	public:		const AffineTransformation& getTransform() const { return xf; }
	protected:	Executor& parentExecutor;
	protected:	AffineTransformation xf;
};

static Path& makeLinePath(Path& p, Interpreter& impd, ArgumentsContainer& args, Path::size_type maxSize
		, int minPairs = 2);
static Path& makeRectPath(Path& p, Interpreter& impd, ArgumentsContainer& args, double curveQuality);
static Path& makeEllipsePath(Path& p, Interpreter& impd, ArgumentsContainer& args, double curveQuality, IVGExecutor::FormatVersion formatVersion);
static Path& makeStarPath(Path& p, Interpreter& impd, ArgumentsContainer& args);
static Path& makePolygonPath(Path& p, Interpreter& impd, ArgumentsContainer& args, Path::size_type maxSize);

enum TextAnchor { LEFT_ANCHOR, CENTER_ANCHOR, RIGHT_ANCHOR };
static TextAnchor parseAnchor(Interpreter& impd, const String* s);
static double calcTextAnchorOffset(TextAnchor anchor, double advance);
static AffineTransformation parseTransformationBlock(Interpreter& impd, const String& source);

class PathInstructionExecutor : public Executor {
	public:		PathInstructionExecutor(IVGExecutor& ivgExecutor, Path& path, double curveQuality
						, Path::size_type maxSize)
						: ivgExecutor(ivgExecutor), path(path), curveQuality(curveQuality), maxSize(maxSize)
						, anchorOrigin(0.0, 0.0) {
				};
	public:		virtual bool format(Interpreter& impd, const FormatInfo& formatInfo) {
					(void)impd; (void)formatInfo;
					return false;
				}
	public:		virtual bool execute(Interpreter& impd, const String& instruction, const String& arguments) {
					const int foundInstruction = findPathInstructionType(IMPD::lossless_cast<int>(instruction.size()), instruction.c_str());
					if (foundInstruction < 0) {
						return false;
					}
					// `appendChecked` covers the sub-shape instructions, but `line-to`, `line-angle`, `bezier-to`,
					// `arc-to`, `arc-sweep` and `arc-move` emit straight into `path`. The line instructions stop at
					// `maxSize` and the others add one curve each, so one check per instruction bounds the overshoot.
					checkPathSize(path.size(), maxSize);
					ArgumentsContainer args(ArgumentsContainer::parse(impd, arguments));
					Vertex& ao = anchorOrigin;
					Path subPath;
					switch (foundInstruction) {
						case PATH_MOVE_TO_INSTRUCTION: {
							double numbers[2];
							parseNumberList(impd, args.fetchRequired(0), numbers, 2, 2);
							path.moveTo(numbers[0] + ao.x, numbers[1] + ao.y);
							args.throwIfAnyUnfetched();
							return true;
						}
						case PATH_MOVE_ANGLE_INSTRUCTION: {
							StringVector elems;
							int count = impd.parseList(args.fetchRequired(0), elems, true, false, 2, INT_MAX);
							if ((count & 1) != 0) {
								impd.throwBadSyntax("The \"move-angle\" instruction requires an even number of values.");
							}
							args.throwIfAnyUnfetched();
							Vertex pos(path.getPosition());
							for (int i = 0; i < count; i += 2) {
								const double a = impd.toDouble(elems[i]) * DEGREES;
								const double l = impd.toDouble(elems[i + 1]);
								pos = Vertex(pos.x + cos(a) * l, pos.y + sin(a) * l);
							}
							path.moveTo(pos.x, pos.y);
							return true;
						}
						case PATH_LINE_TO_INSTRUCTION: {
							StringVector elems;
							const int count = impd.parseList(args.fetchRequired(0), elems, true, false, 2, INT_MAX);
							if ((count & 1) != 0) {
								impd.throwBadSyntax("The \"line-to\" instruction requires an even number of coordinates.");
							}
							args.throwIfAnyUnfetched();
							for (int i = 0; i < count && path.size() <= maxSize; i += 2) {
								path.lineTo(impd.toDouble(elems[i]) + ao.x, impd.toDouble(elems[i + 1]) + ao.y);
							}
							return true;
						}
						case PATH_LINE_ANGLE_INSTRUCTION: {
							StringVector elems;
							const int count = impd.parseList(args.fetchRequired(0), elems, true, false, 2, INT_MAX);
							if ((count & 1) != 0) {
								impd.throwBadSyntax("The \"line-angle\" instruction requires an even number of values.");
							}
							args.throwIfAnyUnfetched();
							Vertex pos(path.getPosition());
							for (int i = 0; i < count && path.size() <= maxSize; i += 2) {
								const double a = impd.toDouble(elems[i]) * DEGREES;
								const double l = impd.toDouble(elems[i + 1]);
								pos = Vertex(pos.x + cos(a) * l, pos.y + sin(a) * l);
								path.lineTo(pos.x, pos.y);
							}
							return true;
						}
						case PATH_BEZIER_TO_INSTRUCTION: {
							double n[6];
							const int count = parseNumberList(impd, args.fetchRequired(0), n, 4, 6);
							args.throwIfAnyUnfetched();
							if (count == 4) {
								path.quadraticTo(n[0] + ao.x, n[1] + ao.y, n[2] + ao.x, n[3] + ao.y, curveQuality);
							} else if (count == 6) {
								path.cubicTo(n[0] + ao.x, n[1] + ao.y, n[2] + ao.x, n[3] + ao.y, n[4] + ao.x, n[5] + ao.y, curveQuality);
							} else {
								impd.throwBadSyntax("The \"bezier-to\" instruction requires 4 or 6 numbers.");
							}
							return true;
						}
						case PATH_ARC_TO_INSTRUCTION: {
							double nums[4];
							const int count = parseNumberList(impd, args.fetchRequired(0), nums, 3, 4);
							double end[2] = { nums[0], nums[1] };
							const double rx = nums[2];
							const double ry = (count == 4 ? nums[3] : rx);
							bool sweepCW = true;
							bool largeArc = false;
							double rotate = 0.0;
							const String* turn = args.fetchOptional("turn");
							if (turn != 0) {
								const String turnLower = impd.toLower(*turn);
								if (turnLower == "ccw") {
									sweepCW = false;
								} else if (turnLower != "cw") {
									impd.throwBadSyntax(String("Invalid \"arc-to\" turn \"") + *turn + "\".");
								}
							}
							const String* large = args.fetchOptional("large");
							if (large != 0) {
								largeArc = impd.toBool(*large);
							}
							const String* rotateArg = args.fetchOptional("rotate");
							if (rotateArg != 0) {
								rotate = impd.toDouble(*rotateArg);
							}
							args.throwIfAnyUnfetched();
							const Vertex endPos(end[0] + ao.x, end[1] + ao.y);
							appendArcSegment(path.getPosition(), endPos, rx, ry, rotate, sweepCW, largeArc, curveQuality, path);
							path.lineTo(endPos.x, endPos.y);
							return true;
						}
						case PATH_ARC_SWEEP_INSTRUCTION:
						case PATH_ARC_MOVE_INSTRUCTION: {
							double nums[3];
							parseNumberList(impd, args.fetchRequired(0), nums, 3, 3);
							args.throwIfAnyUnfetched();
							const double sweepRadians = min(max(nums[2] * DEGREES, -PI2), PI2);
							if (foundInstruction == PATH_ARC_SWEEP_INSTRUCTION) {
								path.arcSweep(nums[0] + ao.x, nums[1] + ao.y, sweepRadians, 1.0, 1.0, curveQuality);
							} else {
								path.arcMove(nums[0] + ao.x, nums[1] + ao.y, sweepRadians, 1.0, 1.0);
							}
							return true;
						}
						case PATH_ANCHOR_INSTRUCTION: {
							const String* coords = args.fetchOptional(0);
							args.throwIfAnyUnfetched();
							if (coords == 0) {
								anchorOrigin = path.getPosition();
							} else {
								double nums[2];
								parseNumberList(impd, *coords, nums, 2, 2);
								anchorOrigin.x = nums[0];
								anchorOrigin.y = nums[1];
							}
							return true;
						}
						case PATH_CURSOR_INSTRUCTION: {
							Vertex ep = path.getPosition();
							if (!isfinite(ep.x) || !isfinite(ep.y)) {
								impd.throwRunTimeError("Path position out of range.");
							}
							const String* simple = args.fetchOptional(0, true);
							if (simple != 0) {
								impd.set(*simple, impd.toString(ep.x) + String(",") + impd.toString(ep.y));
							}
							const String* xVar = args.fetchOptional("x", true);
							if (xVar != 0) {
								impd.set(*xVar, impd.toString(ep.x));
							}
							const String* yVar = args.fetchOptional("y", true);
							if (yVar != 0) {
								impd.set(*yVar, impd.toString(ep.y));
							}
							args.throwIfNoneFetched();
							args.throwIfAnyUnfetched();
							return true;
						}
						case PATH_LINE_INSTRUCTION: {
							appendChecked(makeLinePath(subPath, impd, args, maxSize));
							return true;
						}
						case PATH_RECT_INSTRUCTION: {
							appendChecked(makeRectPath(subPath, impd, args, curveQuality));
							return true;
						}
						case PATH_ELLIPSE_INSTRUCTION: {
							appendChecked(makeEllipsePath(subPath, impd, args, curveQuality, IVGExecutor::IVG_3));
							return true;
						}
						case PATH_STAR_INSTRUCTION: {
							appendChecked(makeStarPath(subPath, impd, args));
							return true;
						}
						case PATH_POLYGON_INSTRUCTION: {
							appendChecked(makePolygonPath(subPath, impd, args, maxSize));
							return true;
						}
						case PATH_TEXT_INSTRUCTION: {
							const String* s;
							// `base` is local, like `at`, because `appendChecked` adds the anchor origin to the text.
							const Vertex pos(path.getPosition());
							Vertex base(pos.x - ao.x, pos.y - ao.y);
							if ((s = args.fetchOptional("at", true)) != 0) {
								double at[2];
								parseNumberList(impd, *s, at, 2, 2);
								base = Vertex(at[0], at[1]);
							}
							const TextAnchor anchor = parseAnchor(impd, args.fetchOptional("anchor", true));
							const UniString text = impd.unescapeToUni(args.fetchRequired(0, true));
							args.throwIfAnyUnfetched();
							double advance = 0.0;
							Path textPath = ivgExecutor.makeTextPath(impd, text, maxSize - path.size(), advance);
							const double offset = calcTextAnchorOffset(anchor, advance);
							textPath.transform(AffineTransformation().translate(base.x - offset, base.y));
							appendChecked(textPath);
							path.moveTo(base.x + (advance - offset) + ao.x, base.y + ao.y);
							return true;
						}
						case PATH_PATH_INSTRUCTION: {
							const String* svgArgument = args.fetchOptional("svg");
							const String* definitionArgument = (svgArgument != 0 ? 0 : &args.fetchRequired(0, false));
							const String* transformArgument = args.fetchOptional("transform");
							Path fragment;
							ivgExecutor.buildPath(impd, svgArgument, definitionArgument, transformArgument, maxSize - path.size()
									, fragment);
							args.throwIfAnyUnfetched();
							appendChecked(fragment);
							return true;
						}
						case PATH_CLOSE_INSTRUCTION: {
							args.throwIfAnyUnfetched();
							path.close();
							return true;
						}
					}
					return false;
				}
	public:		virtual void trace(Interpreter& impd, const WideString& s) { ivgExecutor.trace(impd, s); }
	public:		virtual bool progress(Interpreter& impd, int maxStatementsLeft) { return ivgExecutor.progress(impd, maxStatementsLeft); }
	public:		virtual bool load(Interpreter& impd, const WideString& filename, String& contents) { return ivgExecutor.load(impd, filename, contents); }
	public:		virtual bool meta(Interpreter& impd, const String& key, const String& arguments) {
					(void)impd; (void)key; (void)arguments;
					return false;
				}
	protected:	void appendChecked(Path& p) {
					if (anchorOrigin.x != 0.0 || anchorOrigin.y != 0.0) {
						p.transform(AffineTransformation().translate(anchorOrigin.x, anchorOrigin.y));
					}
					checkPathSize(path.size() + p.size(), maxSize);
					path.append(p);
				}
	protected:	IVGExecutor& ivgExecutor;
	protected:	Path& path;
	protected:	const double curveQuality;
	protected:	const Path::size_type maxSize;
	protected:	Vertex anchorOrigin;
};

static AffineTransformation parseTransformationBlock(Interpreter& impd, const String& source) {
	TransformationExecutor xfExecutor(impd.getExecutor());
	Interpreter newInterpreter(xfExecutor, impd);	// Share the parent document's format declarations.
	newInterpreter.run(source);
	return xfExecutor.getTransform();
}

static double calcCurveQualityForTransform(const AffineTransformation& xf) {
	return min(max(sqrt(max(square(xf.matrix[0][0]) + square(xf.matrix[1][0])
			, square(xf.matrix[0][1]) + square(xf.matrix[1][1]))), MIN_CURVE_QUALITY), MAX_CURVE_QUALITY);
}

/* --- Gradients --- */

struct GradientSpec {
// FIX : reverseRadialStops is always true?
	GradientSpec(const Interpreter& impd, const String& s, bool reverseRadialStops = false);
	struct StopSpec {
		double position;
		String color;
	};
	bool isRadial;
	double coords[4];
	vector<StopSpec> stops;
};

GradientSpec::GradientSpec(const Interpreter& impd, const String& source, bool reverseRadialStops) {
	ArgumentsContainer gradientArgs(ArgumentsContainer::parse(impd, source));

	isRadial = false;
	const String gradientType = gradientArgs.fetchRequired(0);
	const String gradientTypeLower = impd.toLower(gradientType);
	if (gradientTypeLower == "radial") {
		isRadial = true;
	} else if (gradientTypeLower != "linear") {
		impd.throwBadSyntax(String("Unrecognized gradient type \"") + gradientType + "\".");
	}
	reverseRadialStops = reverseRadialStops && isRadial;

	const int count = parseNumberList(impd, gradientArgs.fetchRequired(1), coords, (isRadial ? 3 : 4), 4);
	if (count == 3) {
		coords[3] = coords[2];
	}
	if (isRadial && (coords[2] < 0.0 || coords[3] < 0.0)) {
			impd.throwRunTimeError(String("Negative radial gradient radius \"")
					+ impd.toString(coords[coords[2] < 0.0 ? 2 : 3]) + "\".");
	}

	const String* s = gradientArgs.fetchOptional("stops");
	if (s != 0) {
		StringVector stopsList;
		int stopsListCount = impd.parseList(*s, stopsList, true, false, 2, 100000);
		if ((stopsListCount & 1) != 0) {
			impd.throwBadSyntax(String("Invalid gradient stop list \"") + *s + "\" (odd number of elements).");
		}

		double lastPosition = 0.0;
		stops.resize(stopsListCount / 2);		
		vector<StopSpec>::iterator outIt = stops.begin();
		for (StringVector::const_iterator it = stopsList.begin(), e = stopsList.end(); it != e; it += 2) {
			double position = impd.toDouble(*it);
			if (position < lastPosition || position > 1.0) {
				impd.throwBadSyntax(String("Invalid gradient stop position \"") + impd.toString(position) + "\".");
			}
			lastPosition = position;
			outIt->position = (reverseRadialStops ? 1.0 - position : position);
			outIt->color = *(it + 1);
			++outIt;
		}
		assert(outIt == stops.end());
		if (reverseRadialStops) {
			reverse(stops.begin(), stops.end());
		}
	} else {
		stops.resize(2);
		stops[0].position = 0.0;
		stops[1].position = 1.0;
		stops[(reverseRadialStops ? 1 : 0)].color = gradientArgs.fetchRequired("from");
		stops[(reverseRadialStops ? 0 : 1)].color = gradientArgs.fetchRequired("to");
	}

	gradientArgs.throwIfAnyUnfetched();
}

/* --- Patterns --- */

PatternBase::PatternBase(int scale) : scale(scale) { }

void PatternBase::makePattern(Interpreter& impd, IVGExecutor& executor, Context& parentContext, const String& source
		, bool inheritState) {
	if (!inheritState) {
		Context patternContext(*this, AffineTransformation().scale(scale), parentContext.accessBudget());
		executor.runInNewContext(impd, patternContext, source);
		return;
	}
	Context patternContext(*this, parentContext);
	patternContext.initState.transformation = AffineTransformation().scale(scale);
	patternContext.initState.mask = 0;
	patternContext.state.transformation = patternContext.initState.transformation;
	patternContext.state.mask = 0;
	executor.runInNewContext(impd, patternContext, source);
}

template<> void PatternPainter<Mask8>::blendWithARGB32(const Renderer<ARGB32>& source) {
	if (image.get() == 0) {
		Interpreter::throwRunTimeError("Undeclared \"bounds\" definition.");
	}
	(*image) |= Converter<ARGB32, Mask8>(source);
}

template<> void PatternPainter<ARGB32>::blendWithMask8(const Renderer<Mask8>& source) {
	if (image.get() == 0) {
		Interpreter::throwRunTimeError("Undeclared \"bounds\" definition.");
	}
	(*image) |= Converter<Mask8, ARGB32>(source);
}

/* --- Masks --- */

FadedMask::FadedMask(const Renderer<Mask8>& mask, Mask8::Pixel opacity)
		: solid(opacity), multiplier(mask, solid), output(opacity != 255 ? multiplier : mask) { }
FadedMask::operator const Renderer<Mask8>&() const { return output; }

/* --- Canvas --- */

template<> void Canvas::blend<ARGB32>(const Renderer<ARGB32>& source) { blendWithARGB32(source); }
template<> void Canvas::blend<Mask8>(const Renderer<Mask8>& source) { blendWithMask8(source); }

template<class PIXEL_TYPE> void Canvas::parsePaintOfType(Interpreter& impd, IVGExecutor& executor, Context& context
			, ArgumentsContainer& args, Paint& paint) const {
	const String* s;

	// Important to parse pattern first so that we don't apply other attributes (e.g. "relative") before we draw the texture.
	if ((s = args.fetchOptional("pattern", false)) != 0) {
		if (!Interpreter::isBracketBlock(*s)) {
			const IMPD::WideString name = impd.unescapeToWide(*s);
			IVGExecutor::PatternMap::const_iterator it = executor.getDefinedPatterns().find(name);
			if (it == executor.getDefinedPatterns().end()) {
				Interpreter::throwRunTimeError(String("Undefined pattern \"") + convertWideToUTF8String(name) + "\".");
			}
			paint.painter = it->second;
		} else {
			std::unique_ptr< PatternPainter<PIXEL_TYPE> > patternPainter(new PatternPainter<PIXEL_TYPE>(context.calcPatternScale()));
			patternPainter->makePattern(impd, executor, context, *s);
			paint.painter = patternPainter.release();
		}
	} else if ((s = args.fetchOptional("gradient")) != 0) {
		GradientSpec spec(impd, *s, true);
		vector< typename Gradient<PIXEL_TYPE>::Stop > stops(spec.stops.size());
		typename vector< typename Gradient<PIXEL_TYPE>::Stop >::iterator outIt = stops.begin();
		vector< GradientSpec::StopSpec >::const_iterator e = spec.stops.end();
		for (vector< GradientSpec::StopSpec >::const_iterator it = spec.stops.begin(); it != e; ++it) {
			outIt->position = it->position;
			outIt->color = parseColor<PIXEL_TYPE>(impd, it->color);
			++outIt;
		}
		assert(outIt == stops.end());
		
		if (!spec.isRadial) {
			paint.painter = new LinearGradientPainter<PIXEL_TYPE>(
					spec.coords[0], spec.coords[1], spec.coords[2], spec.coords[3]
					, IMPD::lossless_cast<int>(stops.size()), (stops.empty() ? 0 : &stops[0]));
		} else {	// NuXPixels radial ascend goes to max in the center
			paint.painter = new RadialGradientPainter<PIXEL_TYPE>(
					spec.coords[0], spec.coords[1], spec.coords[2], spec.coords[3]
					, IMPD::lossless_cast<int>(stops.size()), (stops.empty() ? 0 : &stops[0]));
		}
	} else if ((s = args.fetchOptional(0)) != 0) {
		paint.painter = new ColorPainter<PIXEL_TYPE>(parseColor<PIXEL_TYPE>(impd, *s));
	}
	if ((s = args.fetchOptional("opacity")) != 0) {
		paint.opacity = parseOpacity(impd, *s);
	}
	if ((s = args.fetchOptional("relative")) != 0) {
		paint.relative = impd.toBool(*s);
	}
	if ((s = args.fetchOptional("transform", false)) != 0) {
		paint.transformation = parseTransformationBlock(impd, *s);
	}
}

/* --- Context --- */

Context::Context(Canvas& canvas, const AffineTransformation& initialTransform, IVGBudget& budget)
		: canvas(canvas), budget(budget) {
	initState.transformation = initialTransform;
	state.transformation = initState.transformation;
	initState.textStyle.fill.painter = new ColorPainter<ARGB32>(0xFF000000);
	state.textStyle.fill.painter = initState.textStyle.fill.painter;
}

Context::Context(Canvas& canvas, Context& parentContext)
		: canvas(canvas), budget(parentContext.budget), initState(parentContext.state), state(parentContext.state) { }

/*
	Charges the path, then what dashing and stroke expansion produce, then the pixels, each before the work it pays for.
	Dashing and stroke expansion stop at the budget.
*/
void Context::stroke(const Path& path, Stroke& stroke, const Rect<double>& paintSourceBounds, double widthMultiplier) {
	if (stroke.paint.isVisible() && stroke.width > EPSILON) {
		budget.chargePathSegments(static_cast<double>(path.size()));
		Path strokePath(path);
		if (stroke.gap > EPSILON) {
			double l = stroke.dash + stroke.gap;
			double dashOffset = fmod(fmod(stroke.dashOffset, l) + l, l);  // floor modulo trick
			strokePath.dash(stroke.dash, stroke.gap, dashOffset, budget.calcPathSegmentLimit() + 1);
			budget.chargePathSegments(static_cast<double>(strokePath.size()));
		}
		strokePath.stroke(stroke.width * widthMultiplier, stroke.caps, stroke.joints, stroke.miterLimit
				, calcCurveQuality(), budget.calcPathSegmentLimit() + 1);
		budget.chargePathSegments(static_cast<double>(strokePath.size()));
		strokePath.transform(state.transformation);
		PolygonMask polygonMask(strokePath, canvas.getBounds());
		if (!polygonMask.isValid()) {
			Interpreter::throwRunTimeError("Vertices fall outside the valid coordinate range [-8388607..8388607].");
		}
		const IntRect painted = polygonMask.calcBounds().calcIntersection(canvas.getBounds());
		budget.chargePixels(static_cast<double>(painted.width) * painted.height);
		stroke.paint.doPaint(*this, paintSourceBounds, CombinedMask(polygonMask, state.mask, state.options.gammaTable));
	}
}

void Context::fill(const Path& path, Paint& fill, bool evenOddFillRule, const Rect<double>& paintSourceBounds) {
	if (fill.isVisible()) {
		const FillRule* fillRule = evenOddFillRule
				? static_cast<const FillRule*>(&PolygonMask::evenOddFillRule)
				: static_cast<const FillRule*>(&PolygonMask::nonZeroFillRule);
		budget.chargePathSegments(static_cast<double>(path.size()));
		Path fillPath(path);
		fillPath.closeAll();
		fillPath.transform(state.transformation);
		PolygonMask polygonMask(fillPath, canvas.getBounds(), *fillRule);
		if (!polygonMask.isValid()) {
			Interpreter::throwRunTimeError("Vertices fall outside the valid coordinate range [-8388607..8388607].");
		}
		const IntRect painted = polygonMask.calcBounds().calcIntersection(canvas.getBounds());
		budget.chargePixels(static_cast<double>(painted.width) * painted.height);
		fill.doPaint(*this, paintSourceBounds, CombinedMask(polygonMask, state.mask, state.options.gammaTable));
	}
}

void Context::draw(const Path& path) {
	const Rect<double> pathBounds(path.calcFloatBounds());
	fill(path, state.fill, state.evenOddFillRule, pathBounds);
	stroke(path, state.pen, pathBounds, 1.0);
}

void Context::resetState() {
	state = initState;
}

const RLERaster<Mask8>* Context::getInitialMask() const {
	return initState.mask;
}

void Context::restoreInitialMask() {
	state.mask = initState.mask;
}

double Context::calcCurveQuality() const {
	return calcCurveQualityForTransform(state.transformation) * state.options.curveQuality;
}

int Context::calcPatternScale() const {
	const AffineTransformation& xf = state.transformation;
	const double scale = sqrt(max(square(xf.matrix[0][0]) + square(xf.matrix[1][0])
			, square(xf.matrix[0][1]) + square(xf.matrix[1][1])));
	const double scaled = ceil(scale * state.options.patternResolution - 0.0001);
	// A pattern raster is its bounds times this scale, and `checkBounds` caps that at the maximum canvas
	// dimension, so a larger factor can never produce a usable pattern. Clamping keeps the conversion to
	// `int` defined and lets `defineBounds` report the real range error instead of a wrapped one.
	if (!isfinite(scaled) || scaled > 32767.0) {
		return 32767;
	}
	return static_cast<int>(max(scaled, 1.0));
}

enum IVGInstruction {
	RECT_INSTRUCTION, PEN_INSTRUCTION, FILL_INSTRUCTION, PATH_INSTRUCTION, MATRIX_INSTRUCTION, SCALE_INSTRUCTION
	, ROTATE_INSTRUCTION, OFFSET_INSTRUCTION, SHEAR_INSTRUCTION, CONTEXT_INSTRUCTION, WIPE_INSTRUCTION
	, OPTIONS_INSTRUCTION, RESET_INSTRUCTION, ELLIPSE_INSTRUCTION, STAR_INSTRUCTION, MASK_INSTRUCTION
	, BOUNDS_INSTRUCTION, DEFINE_INSTRUCTION, FONT_INSTRUCTION, TEXT_INSTRUCTION, IMAGE_INSTRUCTION
	, LINE_INSTRUCTION, POLYGON_INSTRUCTION
};

/*
	Generated by https://github.com/malstrom72/QuickHashGen from STRINGS, one per line:
	node QuickHashGenCLI.node.js --seed 1
*/
static int findIVGInstruction(size_t n /* string length */, const char* s /* zero-terminated string */) {
	static const char* STRINGS[23] = {
		"rect", "pen", "fill", "path", "matrix", "scale", "rotate", "offset", "shear",
		"context", "wipe", "options", "reset", "ellipse", "star", "mask", "bounds",
		"define", "font", "text", "image", "line", "polygon"
	};
	static const int HASH_TABLE[256] = {
		1, -1, -1, -1, 17, -1, -1, -1, 2, -1, -1, -1, -1, -1, -1, -1,
		-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 16, -1, -1, -1,
		-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
		-1, -1, 6, -1, -1, -1, 14, -1, 18, -1, -1, -1, -1, -1, -1, 20,
		-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
		-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
		-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 13, -1, -1,
		-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
		3, -1, -1, -1, 5, -1, -1, 11, -1, -1, 4, -1, -1, -1, -1, 15,
		19, -1, -1, 8, -1, -1, -1, -1, -1, -1, -1, -1, 21, -1, -1, -1,
		-1, -1, -1, -1, -1, -1, -1, -1, 0, -1, -1, -1, -1, -1, -1, -1,
		-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
		-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
		-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 9, 7, -1, -1,
		-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
		22, -1, -1, 10, -1, -1, -1, -1, -1, -1, 12, -1, -1, -1, -1, -1
	};
	const unsigned char* p = (const unsigned char*) s;
	assert(s[n] == '\0');
	if (n < 3 || n > 7) {
		return -1;
	}
	int stringIndex = HASH_TABLE[(p[3] * p[0]) & 255u];
	return (stringIndex >= 0 && strcmp(s, STRINGS[stringIndex]) == 0) ? stringIndex : -1;
}

/* --- IVGExecutor --- */

IVGExecutor::IVGExecutor(Canvas& canvas, IVGBudget& budget, const NuXPixels::AffineTransformation& initialTransform)
		: budget(budget), rootContext(canvas, initialTransform, budget), currentContext(&rootContext)
		, formatVersion(UNKNOWN) { }

void IVGExecutor::parseStroke(Interpreter& impd, ArgumentsContainer& args, Stroke& stroke) {
	const String* s;
	if ((s = args.fetchOptional("width")) != 0) {
		double d = impd.toDouble(*s);
		if (d < 0.0) {
			impd.throwRunTimeError(String("Negative stroke width \"") + impd.toString(d) + "\".");
		}
		stroke.width = d;
	}
	if ((s = args.fetchOptional("caps")) != 0) {
		String capsString = impd.toLower(*s);
		if (capsString == "butt") {
			stroke.caps = Path::BUTT;
		}
		else if (capsString == "round") {
			stroke.caps = Path::ROUND;
		}
		else if (capsString == "square") {
			stroke.caps = Path::SQUARE;
		}
		else {
			impd.throwBadSyntax(String("Unrecognized stroke caps \"") + *s + "\".");
		}
	}
	if ((s = args.fetchOptional("joints")) != 0) {
		String jointsString = impd.toLower(*s);
		if (jointsString == "bevel") {
			stroke.joints = Path::BEVEL;
		}
		else if (jointsString == "curve") {
			stroke.joints = Path::CURVE;
		}
		else if (jointsString == "miter") {
			stroke.joints = Path::MITER;
		}
		else {
			impd.throwBadSyntax(String("Unrecognized stroke joints \"") + *s + "\".");
		}
	}
	if ((s = args.fetchOptional("miter-limit")) != 0) {
		double d = impd.toDouble(*s);
		if (d < 1.0) {
			impd.throwRunTimeError(String("\"miter-limit\" value \"") + impd.toString(d) + "\" out of range [1..infinity).");
		}
		stroke.miterLimit = d;
	}
	if ((s = args.fetchOptional("dash")) != 0) {
		if (impd.toLower(*s) == "none") {
			stroke.dash = 0.0;
			stroke.gap = 0.0;
		} else {
			double numbers[2];
			int count = parseNumberList(impd, *s, numbers, 1, 2);
			double dash = numbers[0];
			if (dash < 0.0) {
				impd.throwRunTimeError(String("Negative dash value \"") + impd.toString(dash) + "\".");
			}
			double gap = (count == 1 ? numbers[0] : numbers[1]);
			if (gap < 0.0) {
				impd.throwRunTimeError(String("Negative gap value \"") + impd.toString(gap) + "\".");
			}
			stroke.dash = dash;
			stroke.gap = gap;
		}
	}
	if ((s = args.fetchOptional("dash-offset")) != 0) {
		stroke.dashOffset = impd.toDouble(*s);
	}
	currentContext->accessCanvas().parsePaint(impd, *this, *currentContext, args, stroke.paint);
	args.throwIfNoneFetched();
	args.throwIfAnyUnfetched();
}

void IVGExecutor::runInNewContext(Interpreter& interpreter, Context& context, const String& source) {
	Context* const lastContext = currentContext;
	try {
		currentContext = &context;
		interpreter.run(source);
		currentContext = lastContext;
	}
	catch (...) {
		currentContext = lastContext;
		throw;
	}
}

bool IVGExecutor::format(Interpreter& impd, const FormatInfo& formatInfo) {
	(void)impd;
	if (!formatInfo.requirements.empty()) {
		return false;
	}
	if (formatInfo.formatId == "ivg-1") { formatVersion = IVG_1; return true; }
	if (formatInfo.formatId == "ivg-2") { formatVersion = IVG_2; return true; }
	if (formatInfo.formatId == "ivg-3") { formatVersion = IVG_3; return true; }
	return false;
}

bool IVGExecutor::meta(Interpreter& impd, const String& key, const String& arguments) {
	(void)impd;
	(void)key;
	(void)arguments;
	return false;
}

void IVGExecutor::trace(Interpreter& impd, const WideString& s) {
	(void)impd;
	wcout << s << endl;
}

bool IVGExecutor::progress(Interpreter& impd, int maxStatementsLeft) {
	(void)impd; (void)maxStatementsLeft;
	return true;
}

bool IVGExecutor::load(Interpreter& impd, const WideString& filename, String& contents) {
	(void)impd; (void)filename; (void)contents;
	return false;
}

Image IVGExecutor::loadImage(Interpreter& impd, const WideString& imageSource, const IntRect* sourceRectangle
		, bool forStretching, double forXSize, bool xSizeIsRelative, double forYSize, bool ySizeIsRelative) {
	(void)impd; (void)imageSource; (void)sourceRectangle; (void)forStretching;
	(void)forXSize; (void)xSizeIsRelative;
	(void)forYSize; (void)ySizeIsRelative;
	return Image();
}

std::vector<const Font*> IVGExecutor::lookupFonts(Interpreter& impd, const WideString& fontName, const UniString& forString) {
	(void)impd; (void)fontName; (void)forString;
	return std::vector<const Font*>();
}

std::vector<const Font*> IVGExecutor::lookupExternalOrInternalFonts(Interpreter& impd, const WideString& name
				, const UniString& forString) {
	if (lastFontName != name) {
		lastFontName = name;
		const FontMap::const_iterator it = embeddedFonts.find(name);
		lastFontPointers = (it != embeddedFonts.end()
				? std::vector<const Font*>(1, &it->second) : std::vector<const Font*>());
	}
	/*
		Only an embedded font can be cached: its pointer lives in embeddedFonts, while lookupFonts() only
		promises its result until the next call, and answers per forString anyway.
	*/
	return (!lastFontPointers.empty() ? lastFontPointers : lookupFonts(impd, name, forString));
}

void IVGExecutor::versionRequired(Interpreter& impd, FormatVersion required, const String& instruction, const String& arguments) {
	if (formatVersion != UNKNOWN && formatVersion < required) {
		const char* requiredString = (required == IVG_3 ? "IVG-3" : "IVG-2");
		String message = String("The \"") + instruction + "\" instruction requires " + requiredString;
		if (!arguments.empty()) {
			message += String(": \"") + instruction + " " + arguments + "\"";
		}
		message += String(".");
		impd.throwBadSyntax(message);
	}
}

void IVGExecutor::executeDefine(Interpreter& impd, const String& instruction, const String& arguments, ArgumentsContainer& args) {
	const String& type = args.fetchRequired(0, true);
	const String& typeLower = impd.toLower(type);
	if (typeLower == "font") {
		versionRequired(impd, IVG_2, instruction, arguments);
		const WideString name = impd.unescapeToWide(args.fetchRequired(1, true));
		const String& definition = args.fetchRequired(2, false);
		args.throwIfAnyUnfetched();

		if (embeddedFonts.find(name) != embeddedFonts.end()) {
			Interpreter::throwRunTimeError(String("Duplicate font definition \"") + convertWideToUTF8String(name) + "\".");
		}
		IVG::FontParser fontParser(this);
		FormatInfo fontFormatInfo;	// Fresh format scope for embedded font documents.
		Interpreter newInterpreter(fontParser, impd, fontFormatInfo);
		newInterpreter.run(definition);
		embeddedFonts[name] = fontParser.finalizeFont();
		lastFontName = WideString();	// must reset cache cause there is no guarantee that STL preserves pointers after insertion
		lastFontPointers.clear();
	} else if (typeLower == "image") {
		versionRequired(impd, IVG_2, instruction, arguments);
		const WideString name = impd.unescapeToWide(args.fetchRequired(1, true));
		const String& definition = args.fetchRequired(2, false);
		const String* s = args.fetchOptional("resolution");
		const double resolution = (s != 0 ? impd.toDouble(*s) : 1.0);
		// The rescaled bounds must still fit `checkBounds`, so a factor above the maximum canvas dimension
		// can never produce a usable image and would only overflow the conversion to `int`.
		if (resolution < 0.0001 || resolution > 32767.0) {
			impd.throwRunTimeError(String("\"resolution\" value \"") + impd.toString(resolution)
					+ "\" out of range [0.0001..32767].");
		}
		args.throwIfAnyUnfetched();

		if (definedImages.find(name) != definedImages.end()) {
			Interpreter::throwRunTimeError(String("Duplicate image definition \"") + convertWideToUTF8String(name) + "\".");
		}

		SelfContainedARGB32Canvas offscreenCanvas(resolution);
		Context imageContext(offscreenCanvas, AffineTransformation().scale(resolution), currentContext->accessBudget());
		runInNewContext(impd, imageContext, definition);
		Image& image = definedImages[name];
		image.xResolution = resolution;
		image.yResolution = resolution;
		image.raster = offscreenCanvas.relinquishRaster();
	} else if (typeLower == "path") {
		versionRequired(impd, IVG_3, instruction, arguments);
		const WideString name = impd.unescapeToWide(args.fetchRequired(1, true));
		const String* svgArgument = args.fetchOptional("svg");
		const String* definitionArgument = (svgArgument != 0 ? 0 : &args.fetchRequired(2, false));
		const String* transformArgument = args.fetchOptional("transform");
		args.throwIfAnyUnfetched();

		if (definedPaths.find(name) != definedPaths.end()) {
			Interpreter::throwRunTimeError(String("Duplicate path definition \"") + convertWideToUTF8String(name) + "\".");
		}

		Path path;
		buildPath(impd, svgArgument, definitionArgument, transformArgument
				, currentContext->accessBudget().calcPathSegmentLimit(), path);
		currentContext->accessBudget().chargePathSegments(static_cast<double>(path.size()));							// It stays in memory, so it is paid for here; each draw pays again.
		definedPaths[name] = path;
	
	} else if (typeLower == "pattern") {
		versionRequired(impd, IVG_3, instruction, arguments);
		const WideString name = impd.unescapeToWide(args.fetchRequired(1, true));
		const String& definition = args.fetchRequired(2, false);
		args.throwIfAnyUnfetched();

		if (definedPatterns.find(name) != definedPatterns.end()) {
			Interpreter::throwRunTimeError(String("Duplicate pattern definition \"") + convertWideToUTF8String(name) + "\".");
		}

		// A named pattern is a global resource, so it is rasterized in a fresh root context (like `define image`)
		// rather than inheriting the drawing state at the definition site. See `PatternBase::makePattern`.
		std::unique_ptr< PatternPainter<NuXPixels::ARGB32> > patternPainter(new PatternPainter<NuXPixels::ARGB32>(currentContext->calcPatternScale()));
		patternPainter->makePattern(impd, *this, *currentContext, definition, false);
		definedPatterns[name] = patternPainter.release();
	} else {
		Interpreter::throwBadSyntax(String("Invalid \"define\" instruction type \"") + type + "\".");
	}
}

/*
	Generated by https://github.com/malstrom72/QuickHashGen from STRINGS, one per line:
	node QuickHashGenCLI.node.js --seed 1
*/
static int findAlignmentKeyword(size_t n /* string length */, const char* s /* string (zero terminated) */) {
	static const char* STRINGS[6] = {
		"left", "center", "right", "top", "middle", "bottom"
	};
	static const int HASH_TABLE[32] = {
		-1, -1, 5, 1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 4, -1, -1,
		-1, -1, 2, -1, 3, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1
	};
	const unsigned char* p = (const unsigned char*) s;
	assert(s[n] == '\0');
	if (n < 3 || n > 6) {
		return -1;
	}
	int stringIndex = HASH_TABLE[(p[0]) & 31u];
	return (stringIndex >= 0 && strcmp(s, STRINGS[stringIndex]) == 0) ? stringIndex : -1;
}

static IntRect expandToIntRect(const Rect<double>& floatRect) {
	IntRect r;
	r.left = static_cast<int>(floor(floatRect.left));
	r.top = static_cast<int>(floor(floatRect.top));
	r.width = static_cast<int>(ceil(floatRect.calcRight())) - r.left;
	r.height = static_cast<int>(ceil(floatRect.calcBottom())) - r.top;
	return r;
}

void IVGExecutor::buildPath(Interpreter& impd, const String* svgArgument, const String* definitionArgument, const String* transformArgument
			, Path::size_type maxSize, Path& path) {
	const double curveQuality = currentContext->calcCurveQuality();
	if (svgArgument != 0) {
		const char* errorString;
		if (!buildPathFromSVG(*svgArgument, curveQuality, path, errorString, maxSize)) {
			impd.throwBadSyntax(errorString);
		}
	} else {
		if (definitionArgument == 0) {
			impd.throwBadSyntax("Missing path definition.");
		}
		const String& arg0 = *definitionArgument;
		if (!Interpreter::isBracketBlock(arg0)) {
			const WideString name = impd.unescapeToWide(impd.expand(arg0));
			PathMap::const_iterator it = definedPaths.find(name);
			if (it == definedPaths.end()) {
				Interpreter::throwRunTimeError(String("Undefined path \"") + convertWideToUTF8String(name) + "\".");
			}
			path = it->second;
		} else {
			PathInstructionExecutor pathExecutor(*this, path, curveQuality, maxSize);
			Interpreter pathInterpreter(pathExecutor, impd);
			pathInterpreter.run(arg0);
		}
	}
	checkPathSize(path.size(), maxSize);

	if (transformArgument != 0) {
		path.transform(parseTransformationBlock(impd, *transformArgument));
	}
}

void IVGExecutor::executeImage(Interpreter& impd, ArgumentsContainer& args) {
	double numbers[4];
	parseNumberList(impd, args.fetchRequired(0), numbers, 2, 2);
	if (fabs(numbers[0]) > COORDINATE_LIMIT || fabs(numbers[1]) > COORDINATE_LIMIT) {
		Interpreter::throwRunTimeError(String("Image coordinates (") + impd.toString(numbers[0]) + String(", ")
				+ impd.toString(numbers[1]) + ") out of range [-1000000..1000000].");
	}
	const Vertex atPosition = Vertex(numbers[0], numbers[1]);
	const WideString imageName = impd.unescapeToWide(args.fetchRequired(1));
	const String* s;
	Mask8::Pixel opacity = 255;
	AffineTransformation imageXF;
	enum HorizontalAlignment {
		NO_HORIZONTAL_ALIGN, LEFT_ALIGN, CENTER_ALIGN, RIGHT_ALIGN
	} horizontalAlignment = NO_HORIZONTAL_ALIGN;
	enum VerticalAlignment {
		NO_VERTICAL_ALIGN, TOP_ALIGN, MIDDLE_ALIGN, BOTTOM_ALIGN
	} verticalAlignment = NO_VERTICAL_ALIGN;
	bool doFitWidth = false;
	double fitWidth;
	bool doFitHeight = false;
	double fitHeight;
	bool doStretch = true;
	bool gotSourceRectangle = false;
	IntRect sourceRectangle;
	if ((s = args.fetchOptional("align")) != 0) {
		bool gotHorizontalAlignment = false;
		bool gotVerticalAlignment = false;
		StringVector elems;
		int count = impd.parseList(*s, elems, true, false, 0, 2);
		for (int i = 0; i < count; ++i) {
			const String alignment = elems[i];
			const String alignmentLower = impd.toLower(alignment);
			int foundAlignment = findAlignmentKeyword(alignmentLower.size(), alignmentLower.c_str());
			if (foundAlignment < 0) {
				impd.throwBadSyntax(String("Unrecognized alignment \"") + alignment + "\".");
			} else if (foundAlignment < 3) {
				if (gotHorizontalAlignment) {
					impd.throwBadSyntax(String("Duplicate horizontal alignment \"") + *s + "\".");
				}
				gotHorizontalAlignment = true;
				horizontalAlignment = static_cast<HorizontalAlignment>(foundAlignment + 1);
			} else {
				assert(foundAlignment < 6);
				if (gotVerticalAlignment) {
					impd.throwBadSyntax(String("Duplicate vertical alignment \"") + *s + "\".");
				}
				gotVerticalAlignment = true;
				verticalAlignment = static_cast<VerticalAlignment>(foundAlignment - 3 + 1);
			}
		}
	}
	if ((s = args.fetchOptional("width")) != 0) {
		doFitWidth = true;
		fitWidth = impd.toDouble(*s);
		if (fitWidth < 0.0 || fitWidth > COORDINATE_LIMIT) {
			impd.throwRunTimeError(String("Image width \"") + impd.toString(fitWidth) + "\" out of range [0..1000000].");
		}
	}
	if ((s = args.fetchOptional("height")) != 0) {
		doFitHeight = true;
		fitHeight = impd.toDouble(*s);
		if (fitHeight < 0.0 || fitHeight > COORDINATE_LIMIT) {
			impd.throwRunTimeError(String("Image height \"") + impd.toString(fitHeight) + "\" out of range [0..1000000].");
		}
	}
	if (doFitWidth || doFitHeight) {
		const String* s = args.fetchOptional("stretch");
		if (s != 0) {
			doStretch = impd.toBool(*s);
		}
	}
	if ((s = args.fetchOptional("opacity")) != 0) {
		opacity = parseOpacity(impd, *s);
	}
	if ((s = args.fetchOptional("transform")) != 0) {
		imageXF = parseTransformationBlock(impd, *s);
	}
	if ((s = args.fetchOptional("clip")) != 0) {
		parseNumberList(impd, *s, numbers, 4, 4);
		for (int i = 0; i < 4; ++i) {
			if (fabs(numbers[i]) > COORDINATE_LIMIT) {
				impd.throwRunTimeError(String("Clip value \"") + impd.toString(numbers[i])
						+ "\" out of range [-1000000..1000000].");
			}
		}
		if (numbers[2] < 0.0) {
			impd.throwRunTimeError(String("Negative clip width \"") + impd.toString(numbers[2]) + "\".");
		}
		if (numbers[3] < 0.0) {
			impd.throwRunTimeError(String("Negative clip height \"") + impd.toString(numbers[3]) + "\".");
		}
		sourceRectangle = IntRect(static_cast<int>(floor(numbers[0]))
				, static_cast<int>(floor(numbers[1]))
				, static_cast<int>(ceil(numbers[2]))
				, static_cast<int>(ceil(numbers[3])));
		gotSourceRectangle = true;
	}
	args.throwIfAnyUnfetched();

	State& state = currentContext->accessState();

	const ImageMap::const_iterator it = definedImages.find(imageName);
	Image image;
	if (it != definedImages.end()) {
		image = it->second;
	} else {
		const AffineTransformation xf = imageXF.transform(state.transformation);
		const double xfXScale = sqrt(square(xf.matrix[0][0]) + square(xf.matrix[1][0]));
		const double xfYScale = sqrt(square(xf.matrix[0][1]) + square(xf.matrix[1][1]));
		const double forXSize = (doFitWidth ? fitWidth : xfXScale);
		const double forYSize = (doFitHeight ? fitHeight : xfYScale);
		image = loadImage(impd, imageName, gotSourceRectangle ? &sourceRectangle : 0
				, doStretch, forXSize, !doFitWidth, forYSize, !doFitHeight);
		if (image.raster == 0) {
			Interpreter::throwRunTimeError(String("Missing image \"") + convertWideToUTF8String(imageName) + "\".");
		}
	}
	assert(image.xResolution > 0);
	assert(image.yResolution > 0);

	assert(image.raster != 0);
	const IntRect rasterBounds = image.raster->calcBounds();
	const Rect<double> subRasterBounds = (gotSourceRectangle ? Rect<double>(sourceRectangle.left * image.xResolution
			, sourceRectangle.top * image.yResolution, sourceRectangle.width * image.xResolution
			, sourceRectangle.height * image.yResolution) : Rect<double>(rasterBounds.left, rasterBounds.top
			, rasterBounds.width, rasterBounds.height));
	if (subRasterBounds.width <= 0 || subRasterBounds.height <= 0) {
		return;
	}
	Canvas& canvas = currentContext->accessCanvas();
	double alignX = 0.0;
	double alignY = 0.0;
	switch (horizontalAlignment) {
		case NO_HORIZONTAL_ALIGN: break;
		case LEFT_ALIGN: alignX = -subRasterBounds.left; break;
		case CENTER_ALIGN: alignX = -subRasterBounds.left - subRasterBounds.width * 0.5; break;
		case RIGHT_ALIGN: alignX = -subRasterBounds.left - subRasterBounds.width; break;
	}
	switch (verticalAlignment) {
		case NO_VERTICAL_ALIGN: break;
		case TOP_ALIGN: alignY = -subRasterBounds.top; break;
		case MIDDLE_ALIGN: alignY = -subRasterBounds.top - subRasterBounds.height * 0.5; break;
		case BOTTOM_ALIGN: alignY = -subRasterBounds.top - subRasterBounds.height; break;
	}
	double scaleX;
	double scaleY;
	if (doStretch) {
		scaleX = (doFitWidth ? fitWidth / subRasterBounds.width : 1.0 / image.xResolution);
		scaleY = (doFitHeight ? fitHeight / subRasterBounds.height : 1.0 / image.yResolution);
	} else {
		if (doFitWidth && doFitHeight) {
			scaleX = min(fitWidth / subRasterBounds.width, fitHeight / subRasterBounds.height);
			scaleY = scaleX;
		} else if (doFitWidth) {
			scaleX = fitWidth / subRasterBounds.width;
			scaleY = scaleX;
		} else {
			assert(doFitHeight);
			scaleY = fitHeight / subRasterBounds.height;
			scaleX = scaleY;
		}
	}
	
	const AffineTransformation textureTransform = AffineTransformation().translate(alignX, alignY)
			.scale(scaleX, scaleY).transform(imageXF).translate(atPosition.x, atPosition.y)
			.transform(state.transformation);
	const double totalXScale = sqrt(square(textureTransform.matrix[0][0]) + square(textureTransform.matrix[1][0]));
	const double totalYScale = sqrt(square(textureTransform.matrix[0][1]) + square(textureTransform.matrix[1][1]));
	if (!isfinite(totalXScale) || !isfinite(totalYScale)) {
		impd.throwRunTimeError("Image scale out of range.");
	}
	if (totalXScale * subRasterBounds.width > COORDINATE_LIMIT
			|| totalYScale * subRasterBounds.height > COORDINATE_LIMIT) {
		const double maxXScale = (subRasterBounds.width > 0.0
				? COORDINATE_LIMIT / subRasterBounds.width : COORDINATE_LIMIT);
		const double maxYScale = (subRasterBounds.height > 0.0
				? COORDINATE_LIMIT / subRasterBounds.height : COORDINATE_LIMIT);
		const double maxScale = min(maxXScale, maxYScale);
		const double actualScale = max(totalXScale, totalYScale);
		impd.throwRunTimeError(String("Image scale ") + Interpreter::toString(actualScale)
				+ String(" out of range (0..") + Interpreter::toString(maxScale) + ").");
	}
	checkTextureTransformation(textureTransform, "Image");

	// FIX : sub in nuxpixels for making a sub-raster?
	const Raster<ARGB32>* raster = image.raster;
	Raster<ARGB32> subRaster(raster->getPixelPointer(), raster->getStride()
			, expandToIntRect(subRasterBounds).calcIntersection(rasterBounds), raster->isOpaque());
	if (gotSourceRectangle) {
		raster = &subRaster;
	}
	
	Texture<ARGB32> texture(*raster, false, textureTransform);
	Renderer<ARGB32>* renderer = &texture;
	Solid<Mask8> opacitySolid(opacity);
	Multiplier<ARGB32, Mask8> opacityMultiplier(*renderer, opacitySolid);
	if (opacity != 255) {
		renderer = &opacityMultiplier;
	}
	// dummy argument if no mask
	Multiplier<ARGB32, Mask8> maskMultiplier(*renderer
			, (state.mask != 0 ? static_cast< const Renderer<Mask8>& >(*state.mask) : opacitySolid));
	if (state.mask != 0) {
		renderer = &maskMultiplier;
	}
	const IntRect painted = renderer->calcBounds().calcIntersection(canvas.getBounds());
	currentContext->accessBudget().chargePixels(static_cast<double>(painted.width) * painted.height);
	canvas.blend(*renderer);
}

// Path-building helpers

// Stops early once the path holds more than maxSize instructions, like buildPathFromSVG with a limit.
static Path& makeLinePath(Path& path, Interpreter& impd, ArgumentsContainer& args, Path::size_type maxSize
		, int minPairs) {
	StringVector elems;
	int count = impd.parseList(args.fetchRequired(0), elems, true, false, minPairs * 2, INT_MAX);
	args.throwIfAnyUnfetched();
	if ((count & 1) != 0) {
		impd.throwBadSyntax("The \"LINE\" instruction requires an even number of coordinates.");
	}
	path.moveTo(impd.toDouble(elems[0]), impd.toDouble(elems[1]));
	for (int i = 2; i < count && path.size() <= maxSize; i += 2) {
		path.lineTo(impd.toDouble(elems[i]), impd.toDouble(elems[i + 1]));
	}
	return path;
}

static Path& makeRectPath(Path& path, Interpreter& impd, ArgumentsContainer& args, double curveQuality) {
	double numbers[4];
	parseNumberList(impd, args.fetchRequired(0), numbers, 4, 4);
	const String* s = args.fetchOptional("rounded");
	args.throwIfAnyUnfetched();
	if (numbers[2] < 0.0) {
		impd.throwRunTimeError(String("Negative rectangle width \"") + impd.toString(numbers[2]) + "\".");
	}
	if (numbers[3] < 0.0) {
		impd.throwRunTimeError(String("Negative rectangle height \"") + impd.toString(numbers[3]) + "\".");
	}
	if (s == 0) {
		path.addRect(numbers[0], numbers[1], numbers[2], numbers[3]);
	} else {
		double rounded[2];
		int count = parseNumberList(impd, *s, rounded, 1, 2);
		if (count == 1) {
			rounded[1] = rounded[0];
		}
		if (rounded[0] < 0.0 || rounded[1] < 0.0) {
			impd.throwRunTimeError(String("Negative rounded corner radius \"")
					+ impd.toString(rounded[0] < 0.0 ? rounded[0] : rounded[1]) + "\".");
		}
		path.addRoundedRect(numbers[0], numbers[1], numbers[2], numbers[3]
				, min(rounded[0], numbers[2] * 0.5), min(rounded[1], numbers[3] * 0.5), curveQuality);
	}
	return path;
}

static Path& makeEllipsePath(Path& path, Interpreter& impd, ArgumentsContainer& args, double curveQuality, IVGExecutor::FormatVersion formatVersion) {
	double parsed[4];
	const int count = parseNumberList(impd, args.fetchRequired(0), parsed, 3, 4);
	const double cx = parsed[0];
	const double cy = parsed[1];
	const double rx = parsed[2];
	const double ry = (count == 4 ? parsed[3] : parsed[2]);
	if (rx < 0.0 || ry < 0.0) {
		impd.throwRunTimeError(String("Negative ellipse radius \"") + impd.toString(rx < 0.0 ? rx : ry) + "\".");
	}

	const String* sweepArg = args.fetchOptional("sweep");
	if (sweepArg == 0) {
		args.throwIfAnyUnfetched();
		if (rx == ry) {
			path.addCircle(cx, cy, rx, curveQuality);
		} else {
			path.addEllipse(cx, cy, rx, ry, curveQuality);
		}
	} else {
		if (formatVersion != IVGExecutor::UNKNOWN && formatVersion < IVGExecutor::IVG_3) {
			impd.throwBadSyntax(String("The ellipse \"sweep\" option requires IVG-3 format."));
		}
		const String* typeArg = args.fetchOptional("type");
		bool typeIsPie = false;
		if (typeArg != 0) {
			String t = impd.toLower(*typeArg);
			if (t == "pie") {
				typeIsPie = true;
			}
			else if (t == "chord") {
				typeIsPie = false;
			}
			else {
				impd.throwBadSyntax(String("Unrecognized ellipse type \"") + *typeArg + "\".");
			}
		}
		args.throwIfAnyUnfetched();

		double sweepVals[2];
		parseNumberList(impd, *sweepArg, sweepVals, 2, 2);
		double startRadians = sweepVals[0] * DEGREES;
		double sweepRadians = sweepVals[1] * DEGREES;
		if (!isfinite(startRadians)) {
			impd.throwRunTimeError(String("Invalid start angle for ellipse: ") + impd.toString(sweepVals[0]));
		}
		if (!isfinite(sweepRadians)) {
			impd.throwRunTimeError(String("Invalid sweep angle for ellipse: ") + impd.toString(sweepVals[1]));
		}
		startRadians = fmod(startRadians, PI2);
		sweepRadians = min(max(sweepRadians, -PI2), PI2);

		// Move to the 0-degree point and then advance along the arc without drawing to the start angle
		path.moveTo(cx + rx, cy);
		path.arcMove(cx, cy, startRadians, rx, ry);
		path.arcSweep(cx, cy, sweepRadians, rx, ry, curveQuality);
		if (typeIsPie) {
			path.lineTo(cx, cy);
		}
		path.close();
	}
	return path;
}

static Path& makeStarPath(Path& path, Interpreter& impd, ArgumentsContainer& args) {
	double numbers[5];
	int count = parseNumberList(impd, args.fetchRequired(0), numbers, 4, 5);
	const String* s = args.fetchOptional("rotation");
	args.throwIfAnyUnfetched();
	double cx = numbers[0];
	double cy = numbers[1];
	double r1 = numbers[3];
	double r2 = (count == 5 ? numbers[4] : r1);
	double rotation = (s != 0 ? impd.toDouble(*s) * DEGREES : 0.0);
	if (!(numbers[2] >= 1.0 && numbers[2] < 10001.0)) {
		impd.throwRunTimeError(String("Star points \"") + impd.toString(numbers[2]) + "\" out of range [1..10000].");
	}
	const int points = static_cast<int>(numbers[2]);
	if (r1 < 0.0 || r2 < 0.0) {
		impd.throwRunTimeError(String("Negative star radius \"") + impd.toString(r1 < 0.0 ? r1 : r2) + "\".");
	}
	return path.addStar(cx, cy, points, r1, r2, rotation);
}

static Path& makePolygonPath(Path& path, Interpreter& impd, ArgumentsContainer& args, Path::size_type maxSize) {
	return makeLinePath(path, impd, args, maxSize, 3).close();
}

static TextAnchor parseAnchor(Interpreter& impd, const String* s) {
	TextAnchor anchor = LEFT_ANCHOR;
	if (s != 0) {
		const String anchorString = impd.toLower(*s);
		if (anchorString == "left") {
			anchor = LEFT_ANCHOR;
		} else if (anchorString == "center") {
			anchor = CENTER_ANCHOR;
		} else if (anchorString == "right") {
			anchor = RIGHT_ANCHOR;
		} else {
			impd.throwBadSyntax(String("Unrecognized anchor \"") + *s + "\".");
		}
	}
	return anchor;
}

static double calcTextAnchorOffset(TextAnchor anchor, double advance) {
	switch (anchor) {
		case LEFT_ANCHOR: return 0.0;
		case CENTER_ANCHOR: return advance * 0.5;
		case RIGHT_ANCHOR: return advance;
	}
	return 0.0;
}

Path IVGExecutor::makeTextPath(Interpreter& impd, const UniString& text, Path::size_type maxSize, double& advance) {
	const State& state = currentContext->accessState();
	if (state.textStyle.fontName.empty()) {
		Interpreter::throwRunTimeError("Writing text requires a font to be set first.");
	}
	const std::vector<const Font*> fonts = lookupExternalOrInternalFonts(impd, state.textStyle.fontName, text);
	if (fonts.empty()) {
		Interpreter::throwRunTimeError(String("Missing font \"")
			+ convertWideToUTF8String(state.textStyle.fontName) + "\".");
	}
	const char* errorString;
	Path textPath;
	const bool success = buildPathForString(text, fonts, state.textStyle.size, state.textStyle.glyphTransform
			, state.textStyle.letterSpacing, currentContext->calcCurveQuality(), textPath, advance
			, errorString, 0, maxSize);
	checkPathSize(textPath.size(), maxSize);
	if (!success) {
		trace(impd, WideString(errorString, errorString + strlen(errorString)));
	}
	return textPath;
}

bool IVGExecutor::execute(Interpreter& impd, const String& instruction, const String& arguments) {
	int foundInstruction = findIVGInstruction(instruction.size(), instruction.c_str());
	if (foundInstruction < 0) {
		return false;
	}
	
	ArgumentsContainer args(ArgumentsContainer::parse(impd, arguments));
	double numbers[6];

	Path drawPath;
	IVGInstruction ivgInstruction = static_cast<IVGInstruction>(foundInstruction);
	switch (ivgInstruction) {
		case RECT_INSTRUCTION: {
			currentContext->draw(makeRectPath(drawPath, impd, args, currentContext->calcCurveQuality()));
			break;
		}

		case PEN_INSTRUCTION: {
			parseStroke(impd, args, currentContext->accessState().pen);
			break;
		}

		case FILL_INSTRUCTION: {
			State& state = currentContext->accessState();
			Canvas& canvas = currentContext->accessCanvas();
			canvas.parsePaint(impd, *this, *currentContext, args, state.fill);
			const String* s = args.fetchOptional("rule");
			if (s != 0) {
				String ruleString = impd.toLower(*s);
				if (ruleString == "non-zero") {
					state.evenOddFillRule = false;
				}
				else if (ruleString == "even-odd") {
					state.evenOddFillRule = true;
				}
				else {
					impd.throwBadSyntax(String("Unrecognized fill rule \"") + *s + "\".");
				}
			}
			args.throwIfNoneFetched();
			args.throwIfAnyUnfetched();
			break;
		}

		case PATH_INSTRUCTION: {
			Path builtPath;
			const String* svgArgument = args.fetchOptional("svg");
			const String* definitionArgument = (svgArgument != 0 ? 0 : &args.fetchRequired(0, false));
			const String* transformArgument = args.fetchOptional("transform");
			if (definitionArgument != 0) {
				versionRequired(impd, IVG_3, instruction, arguments);
			}
			buildPath(impd, svgArgument, definitionArgument, transformArgument
					, currentContext->accessBudget().calcPathSegmentLimit(), builtPath);
			args.throwIfAnyUnfetched();
			if (builtPath.empty()) {
				break;
			}
			if (builtPath.begin()->first != Path::MOVE) {
				Interpreter::throwRunTimeError(String("Invalid first path instruction \"") + instruction + "\".");
			}
			currentContext->draw(builtPath);
			break;
		}
			
		case MATRIX_INSTRUCTION:
		case SCALE_INSTRUCTION:
		case ROTATE_INSTRUCTION:
		case OFFSET_INSTRUCTION:
		case SHEAR_INSTRUCTION: {
			State& state = currentContext->accessState();
			AffineTransformation thisXF = parseSingleTransformation(impd, static_cast<TransformType>(ivgInstruction - MATRIX_INSTRUCTION), args);
			args.throwIfAnyUnfetched();
			// FIX : should reverse concat order as standard in new AffineTransform class?
			state.transformation = checkTransformation(thisXF.transform(state.transformation));
			break;
		}

		case CONTEXT_INSTRUCTION: {
			const String& block = args.fetchRequired(0, false);
			args.throwIfAnyUnfetched();
			Context newContext(currentContext->accessCanvas(), *currentContext);
			runInNewContext(impd, newContext, block);
			break;
		}
		
		case WIPE_INSTRUCTION: {
			Paint wipePaint;
			currentContext->accessCanvas().parsePaint(impd, *this, *currentContext, args, wipePaint);
			args.throwIfNoneFetched();
			args.throwIfAnyUnfetched();
			if (wipePaint.relative) {
				impd.throwRunTimeError("Relative paint is not allowed with the \"wipe\" instruction.");
			}
			if (wipePaint.isVisible()) {
				State& state = currentContext->accessState();
				const IntRect canvasBounds = currentContext->accessCanvas().getBounds();
				const IntRect painted = (state.mask != 0
						? canvasBounds.calcIntersection((*state.mask).calcBounds()) : canvasBounds);
				currentContext->accessBudget().chargePixels(static_cast<double>(painted.width) * painted.height);
				if (state.mask != 0) {
					wipePaint.doPaint(*currentContext, Rect<double>(), *state.mask);
				}
				else {
					wipePaint.doPaint(*currentContext, Rect<double>(), Solid<Mask8>(0xFF));
				}
			}
			break;
		}
		
		case OPTIONS_INSTRUCTION: {
			const String* s;
			State& state = currentContext->accessState();
			if ((s = args.fetchOptional("aa-gamma")) != 0) {
				double d = impd.toDouble(*s);
				if (d < 0.0001 || d > 99.9999) {
					impd.throwRunTimeError(String("\"aa-gamma\" value \"") + impd.toString(d) + "\" out of range [0.0001..99.9999].");
				}
				state.options.setGamma(d);
			}
			if ((s = args.fetchOptional("curve-quality")) != 0) {
				double d = impd.toDouble(*s);
				if (d < 0.0001 || d > 99.9999) {
					impd.throwRunTimeError(String("\"curve-quality\" value \"") + impd.toString(d) + "\" out of range [0.0001..99.9999].");
				}
				state.options.curveQuality = d;
			}
			if ((s = args.fetchOptional("pattern-resolution")) != 0) {
				double d = impd.toDouble(*s);
				if (d < 0.0001 || d > 99.9999) {
					impd.throwRunTimeError(String("\"pattern-resolution\" value \"") + impd.toString(d) + "\" out of range [0.0001..99.9999].");
				}
				state.options.patternResolution = d;
			}
			args.throwIfNoneFetched();
			args.throwIfAnyUnfetched();
			break;
		}
		
		case RESET_INSTRUCTION: {
			args.throwIfAnyUnfetched();
			currentContext->resetState();
			break;
		}
		
		case ELLIPSE_INSTRUCTION: {
			currentContext->draw(makeEllipsePath(drawPath, impd, args, currentContext->calcCurveQuality(), formatVersion));
			break;
		}

		case STAR_INSTRUCTION: {
			currentContext->draw(makeStarPath(drawPath, impd, args));
			break;
		}

		case MASK_INSTRUCTION: { // mask
			State& currentState = currentContext->accessState();
			const IntRect canvasBounds = currentContext->accessCanvas().getBounds();
			const String& arg0 = args.fetchRequired(0, false);
			if (!Interpreter::isBracketBlock(arg0)) {
				const String arg0Lower = impd.toLower(impd.expand(arg0));
				args.throwIfAnyUnfetched();
				if (arg0Lower == "invert") {
					versionRequired(impd, IVG_3, instruction, arguments);
					currentContext->accessBudget().chargePixels(static_cast<double>(canvasBounds.width)
							* canvasBounds.height);
					const RLERaster<Mask8>* baselineMask = currentContext->getInitialMask();
					std::unique_ptr< RLERaster<Mask8> > newMask(new RLERaster<Mask8>
							(canvasBounds, (currentState.mask == 0)
							? static_cast<const Renderer<Mask8>&>(Solid<Mask8>(Mask8::transparent()))
							: (baselineMask == 0) ? static_cast<const Renderer<Mask8>&>(~(*currentState.mask))
							: static_cast<const Renderer<Mask8>&>((*baselineMask) * ~(*currentState.mask))));
					currentState.mask = newMask.release();
					break;
				} else if (arg0Lower == "reset") {
					versionRequired(impd, IVG_3, instruction, arguments);
					currentContext->restoreInitialMask();
					break;
				}
			}
			const String* inverseOption = 0;
			if (formatVersion == UNKNOWN || formatVersion >= IVG_3) {
				inverseOption = args.fetchOptional("inverse");
			}
			const String* invertedOption = 0;
			if ((formatVersion == UNKNOWN || formatVersion <= IVG_2) && inverseOption == 0) {
				invertedOption = args.fetchOptional("inverted");
			}
			args.throwIfAnyUnfetched();
			const bool inverse = (inverseOption != 0 && impd.toBool(*inverseOption));
			const bool inverted = (invertedOption != 0 && impd.toBool(*invertedOption));

			currentContext->accessBudget().chargePixels(static_cast<double>(canvasBounds.width) * canvasBounds.height);
			MaskMakerCanvas maskMaker(canvasBounds);
			Context maskContext(maskMaker, *currentContext);
			State& maskState = maskContext.accessState();
			maskState.pen = Stroke();
			maskState.fill = Paint();
			maskState.fill.painter = new ColorPainter<Mask8>(0xFF);
			maskState.textStyle.fill = Paint();
			maskState.textStyle.fill.painter = new ColorPainter<Mask8>(0xFF);
			maskState.textStyle.outline = Stroke();
			maskState.evenOddFillRule = false;
			maskState.mask = static_cast< RLERaster<Mask8>* >(0);
			runInNewContext(impd, maskContext, arg0);
			std::unique_ptr< RLERaster<Mask8> > newMask(maskMaker.finish());
			if (inverted) {
				(*newMask) = ((currentState.mask != 0)
					? static_cast<const Renderer<Mask8>&>(~((*currentState.mask) * (*newMask)))
					: static_cast<const Renderer<Mask8>&>(~(*newMask)));
			} else if (inverse) {
				(*newMask) = ((currentState.mask != 0)
					? static_cast<const Renderer<Mask8>&>((*currentState.mask) * ~(*newMask))
					: static_cast<const Renderer<Mask8>&>(~(*newMask)));
			} else if (currentState.mask != 0) {
				(*newMask) *= (*currentState.mask);
			}
			currentState.mask = newMask.release();
			break;
		}
		
		case BOUNDS_INSTRUCTION: {
			StringVector elems;
			impd.parseList(args.fetchRequired(0), elems, true, false, 4, 4);
			args.throwIfAnyUnfetched();
			const IntRect newBounds(impd.toInt(elems[0]), impd.toInt(elems[1]), impd.toInt(elems[2])
					, impd.toInt(elems[3]));
			Canvas& canvas = currentContext->accessCanvas();
			currentContext->accessBudget().chargePixels(max(canvas.calcRasterArea(newBounds), 0.0));					// Negative bounds fail in defineBounds, but must not refund first.
			canvas.defineBounds(newBounds);
			break;
		}

		case DEFINE_INSTRUCTION: {
			executeDefine(impd, instruction, arguments, args);
			break;
		}
		
		case FONT_INSTRUCTION: {
			versionRequired(impd, IVG_2, instruction, arguments);
			const String* s;
			State& state = currentContext->accessState();
			if ((s = args.fetchOptional(0, true)) != 0) {
				const WideString newFontName = impd.unescapeToWide(*s);
				if (newFontName.empty()) {
					Interpreter::throwRunTimeError("Invalid font name.");
				}
				if (lookupExternalOrInternalFonts(impd, newFontName, UniString()).empty()) {
					Interpreter::throwRunTimeError(String("Missing font \"")
							+ convertWideToUTF8String(newFontName) + "\".");
				}
				state.textStyle.fontName = newFontName;
			}
			if ((s = args.fetchOptional("color", true)) != 0) {
				ArgumentsContainer colorArgs(ArgumentsContainer::parse(impd, *s));
				currentContext->accessCanvas().parsePaint(impd, *this, *currentContext, colorArgs, state.textStyle.fill);
			}
			if ((s = args.fetchOptional("outline", true)) != 0) {
				ArgumentsContainer outlineArgs(ArgumentsContainer::parse(impd, *s));
				parseStroke(impd, outlineArgs, state.textStyle.outline);
			}
			if ((s = args.fetchOptional("transform", false)) != 0) {
				state.textStyle.glyphTransform = parseTransformationBlock(impd, *s);
			}
			if ((s = args.fetchOptional("size", true)) != 0) {
				double d = impd.toDouble(*s);
				if (d < 0.0001 || d > 1000000.0) {
					impd.throwRunTimeError(String("Font size \"") + impd.toString(d) + "\" out of range [0.0001..1000000].");
				}
				state.textStyle.size = d;
			}
			if ((s = args.fetchOptional("tracking", true)) != 0) {
				state.textStyle.letterSpacing = impd.toDouble(*s);
			}
			args.throwIfNoneFetched();
			args.throwIfAnyUnfetched();
			break;
		}

		case TEXT_INSTRUCTION: {
			versionRequired(impd, IVG_2, instruction, arguments);
			const String* s;
			State& state = currentContext->accessState();
			if ((s = args.fetchOptional("at", true)) != 0) {
				parseNumberList(impd, *s, numbers, 2, 2);
				state.textCaret = Vertex(numbers[0], numbers[1]);
			}
			const TextAnchor anchor = parseAnchor(impd, args.fetchOptional("anchor", true));
			const UniString text = impd.unescapeToUni(args.fetchRequired(0, true));
			const String* caretVariable = args.fetchOptional("caret", true);
			args.throwIfAnyUnfetched();
			double advance = 0.0;
			Path textPath = makeTextPath(impd, text, currentContext->accessBudget().calcPathSegmentLimit(), advance);
			const double offset = calcTextAnchorOffset(anchor, advance);
			state.textCaret.x -= offset;
			textPath.transform(AffineTransformation().translate(state.textCaret.x, state.textCaret.y));
			const Rect<double> pathBounds(textPath.calcFloatBounds());
			currentContext->stroke(textPath, state.textStyle.outline, pathBounds, 2.0);
			currentContext->fill(textPath, state.textStyle.fill, false, pathBounds);
			state.textCaret.x += (anchor == RIGHT_ANCHOR ? 0.0 : advance);
			if (caretVariable != 0) {
				if (!isfinite(state.textCaret.x)) {
					impd.throwRunTimeError("Text caret out of range.");
				}
				impd.set(*caretVariable, impd.toString(state.textCaret.x));
			}
			break;
		}

		case IMAGE_INSTRUCTION: {
			versionRequired(impd, IVG_2, instruction, arguments);
			executeImage(impd, args);
			break;
		}

		case LINE_INSTRUCTION: {
			versionRequired(impd, IVG_3, instruction, arguments);
			makeLinePath(drawPath, impd, args, currentContext->accessBudget().calcPathSegmentLimit());
			const Rect<double> pathBounds(drawPath.calcFloatBounds());
			currentContext->stroke(drawPath, currentContext->accessState().pen, pathBounds, 1.0);
			break;
		}

		case POLYGON_INSTRUCTION: {
			versionRequired(impd, IVG_3, instruction, arguments);
			currentContext->draw(makePolygonPath(drawPath, impd, args
					, currentContext->accessBudget().calcPathSegmentLimit()));
			break;
		}
	}
	
	return true;
}

IVGExecutor::~IVGExecutor() {
	for (ImageMap::iterator it = definedImages.begin(); it != definedImages.end(); ++it) {
		delete it->second.raster;
		it->second.raster = 0;
	}
}

/* --- ARGB32Canvas --- */

ARGB32Canvas::ARGB32Canvas(Raster<ARGB32>& output) : argb32Raster(output) { }

void ARGB32Canvas::parsePaint(Interpreter& impd, IVGExecutor& executor, Context& context, ArgumentsContainer& args, Paint& paint) const {
	parsePaintOfType<ARGB32>(impd, executor, context, args, paint);
}

void ARGB32Canvas::blendWithARGB32(const Renderer<ARGB32>& source) { argb32Raster |= source; }
void ARGB32Canvas::blendWithMask8(const Renderer<Mask8>& source) { argb32Raster |= Converter<Mask8, ARGB32>(source); }
void ARGB32Canvas::defineBounds(const IntRect& newBounds) { (void)newBounds; }
IntRect ARGB32Canvas::getBounds() const { return argb32Raster.calcBounds(); }

/* --- SelfContainedARGB32Canvas --- */

SelfContainedARGB32Canvas::SelfContainedARGB32Canvas(double rescaleBounds) : rescaleBounds(rescaleBounds) { }

void SelfContainedARGB32Canvas::parsePaint(Interpreter& impd, IVGExecutor& executor, Context& context, ArgumentsContainer& args, Paint& paint) const {
	parsePaintOfType<ARGB32>(impd, executor, context, args, paint);
}

void SelfContainedARGB32Canvas::checkBoundsDeclared() const {
	if (raster.get() == 0) {
		Interpreter::throwRunTimeError("Undeclared \"bounds\" definition.");
	}
}

IntRect SelfContainedARGB32Canvas::calcScaledBounds(const IntRect& newBounds) const {
	IntRect scaledBounds = newBounds;
	if (rescaleBounds != 1.0) {
		const double left = newBounds.left * rescaleBounds;
		const double top = newBounds.top * rescaleBounds;
		const double width = newBounds.width * rescaleBounds;
		const double height = newBounds.height * rescaleBounds;
		checkBoundsBeforeScaling(left, top, width, height);
		scaledBounds = expandToIntRect(Rect<double>(left, top, width, height));
	}
	return scaledBounds;
}

void SelfContainedARGB32Canvas::defineBounds(const IntRect& newBounds) {
	const IntRect scaledBounds = calcScaledBounds(newBounds);
	if (raster.get() != 0) {
		Interpreter::throwRunTimeError("Multiple \"bounds\" declarations.");
	}
	checkBounds(scaledBounds);
	raster.reset(new SelfContainedRaster<ARGB32>(scaledBounds));
	(*raster) = Solid<ARGB32>(ARGB32::transparent());
}

double SelfContainedARGB32Canvas::calcRasterArea(const IntRect& newBounds) const {
	const IntRect scaledBounds = calcScaledBounds(newBounds);
	return static_cast<double>(scaledBounds.width) * scaledBounds.height;
}

void SelfContainedARGB32Canvas::blendWithARGB32(const Renderer<ARGB32>& source) { checkBoundsDeclared(); (*raster) |= source; }
void SelfContainedARGB32Canvas::blendWithMask8(const Renderer<Mask8>& source) {
	checkBoundsDeclared();
	(*raster) |= Converter<Mask8, ARGB32>(source);
}
IntRect SelfContainedARGB32Canvas::getBounds() const { checkBoundsDeclared(); return raster->calcBounds(); }
SelfContainedRaster<ARGB32>* SelfContainedARGB32Canvas::accessRaster() { checkBoundsDeclared(); return raster.get(); }
SelfContainedRaster<ARGB32>* SelfContainedARGB32Canvas::relinquishRaster() { checkBoundsDeclared(); return raster.release(); }

/* --- Font --- */

Font::Metrics::Metrics() : upm(0.0), ascent(0.0), descent(0.0), linegap(0.0) { }

Font::Font() { }

Font::Font(const Metrics& metrics, const std::vector<Font::Glyph>& glyphs
		, const std::vector<KerningPair>& kerningPairs) : metrics(metrics), glyphs(glyphs), kerningPairs(kerningPairs) {
	if (!glyphs.empty()) {
		for (std::vector<Font::Glyph>::const_iterator it = glyphs.begin() + 1; it != glyphs.end(); ++it) {
			assert(it->character > (it - 1)->character);
		}
	}
	if (!kerningPairs.empty()) {
		for (std::vector<Font::KerningPair>::const_iterator it = kerningPairs.begin() + 1; it != kerningPairs.end(); ++it) {
			assert(it->characters > (it - 1)->characters);
		}
	}
}

static bool compareGlyphWithCharacter(const Font::Glyph& glyph, UniChar character) {
	return glyph.character < character;
}

const Font::Glyph* Font::findGlyph(UniChar forCharacter) const {
	const std::vector<Glyph>::const_iterator it = std::lower_bound(glyphs.begin(), glyphs.end(), forCharacter
			, compareGlyphWithCharacter);
	return (it != glyphs.end() && it->character == forCharacter ? &(*it) : 0);
}

static bool compareKerningPairWithCharPair(const Font::KerningPair& kerningPair, const std::pair<UniChar, UniChar>& charPair) {
	return kerningPair.characters < charPair;
}

const double Font::findKerningAdjust(UniChar characterA, UniChar characterB) const {
	const std::pair<UniChar, UniChar> charPair(characterA, characterB);
	const std::vector<KerningPair>::const_iterator it = std::lower_bound(kerningPairs.begin(), kerningPairs.end()
			, charPair, compareKerningPairWithCharPair);
	return (it != kerningPairs.end() && it->characters == charPair ? it->adjust : 0.0);
}

const Font::Metrics& Font::getMetrics() const {
	return metrics;
}

struct BuildPathFontInfo {
	double mpu;
	AffineTransformation scaledXF;
	double effectiveQuality;
};

// Stops early once the path holds more than maxSize instructions, like buildPathFromSVG with a limit.
static bool buildPathForString(const UniString& string, const std::vector<const Font*>& fonts, double size
		, const AffineTransformation& glyphTransform, double letterSpacing, double curveQuality, Path& path
		, double& advance, const char*& errorString, UniChar lastCharacter, Path::size_type maxSize) {
	assert(!fonts.empty());
	std::vector<BuildPathFontInfo> fontInfos;
	fontInfos.reserve(fonts.size());
	for (std::vector<const Font*>::const_iterator fontIt = fonts.begin(); fontIt != fonts.end(); ++fontIt) {
		BuildPathFontInfo fontInfo;
		assert(*fontIt != 0);
		fontInfo.mpu = 1.0 / (*fontIt)->getMetrics().upm;
		fontInfo.scaledXF = AffineTransformation().scale(fontInfo.mpu).transform(glyphTransform).scale(size);
		fontInfo.effectiveQuality = calcCurveQualityForTransform(fontInfo.scaledXF) * curveQuality;
		fontInfos.push_back(fontInfo);
	}
	bool success = true;
	advance = 0.0;
	const Font* lastFont = 0;
	for (UniString::const_iterator it = string.begin(); it != string.end() && path.size() <= maxSize; ++it) {
		UniChar thisCharacter = *it;
		Path glyphPath;
		const IVG::Font::Glyph* glyph = 0;
		std::vector<BuildPathFontInfo>::const_iterator fontInfoIt = fontInfos.begin();
		std::vector<const Font*>::const_iterator fontIt = fonts.begin();
		while (fontIt != fonts.end() && (glyph = (*fontIt)->findGlyph(thisCharacter)) == 0) {
			++fontIt;
			++fontInfoIt;
		}
		if (glyph == 0) {
			fontIt = fonts.begin();
			fontInfoIt = fontInfos.begin();
			thisCharacter = 0;
			glyph = fonts[0]->findGlyph(thisCharacter);
		}
		const char* thisError = 0;
		if (glyph != 0 && buildPathFromSVG(glyph->svgPath, fontInfoIt->effectiveQuality, glyphPath, thisError
				, maxSize - path.size())) {
			advance += (*fontIt == lastFont
					? (*fontIt)->findKerningAdjust(lastCharacter, thisCharacter) * fontInfoIt->mpu * size : 0.0);
			lastFont = *fontIt;
			lastCharacter = thisCharacter;
			glyphPath.transform(fontInfoIt->scaledXF.translate(advance, 0.0));
			advance += (glyph->advance * fontInfoIt->mpu + letterSpacing) * size;
			path.append(glyphPath);
		} else {
			if (success) {
				errorString = (glyph == 0 ? "Missing glyph" : (thisError == 0 ? "Unknown error" : thisError));
			}
			success = false;
		}
	}
	return success;
}

bool buildPathForString(const UniString& string, const std::vector<const Font*>& fonts, double size
		, const AffineTransformation& glyphTransform, double letterSpacing, double curveQuality, Path& path
		, double& advance, const char*& errorString, UniChar lastCharacter) {
	return buildPathForString(string, fonts, size, glyphTransform, letterSpacing, curveQuality, path, advance
			, errorString, lastCharacter, static_cast<Path::size_type>(-1));
}

/* --- FontParser --- */

FontParser::FontParser(Executor* parentExecutor) : parentExecutor(parentExecutor) { }

bool FontParser::format(Interpreter& impd, const FormatInfo& formatInfo) {
	(void)impd;
	return (formatInfo.formatId == "ivgfont-1" && formatInfo.requirements.empty());
}

bool FontParser::meta(Interpreter& impd, const String& key, const String& arguments) {
	(void)impd;
	(void)key;
	(void)arguments;
	return false;
}

/*
	Generated by https://github.com/malstrom72/QuickHashGen from STRINGS, one per line:
	node QuickHashGenCLI.node.js --seed 1
*/
static int findIVGFontInstruction(size_t n /* string length */, const char* s /* string (zero terminated) */) {
	static const char* STRINGS[3] = {
		"metrics", "glyph", "kern"
	};
	static const int HASH_TABLE[8] = {
		-1, -1, -1, 2, -1, 0, -1, 1
	};
	const unsigned char* p = (const unsigned char*) s;
	assert(s[n] == '\0');
	if (n < 4 || n > 7) {
		return -1;
	}
	int stringIndex = HASH_TABLE[(p[0]) & 7u];
	return (stringIndex >= 0 && strcmp(s, STRINGS[stringIndex]) == 0) ? stringIndex : -1;
}

enum IVGFontInstruction {
	FONT_METRICS_INSTRUCTION, FONT_GLYPH_INSTRUCTION, FONT_KERN_INSTRUCTION
};

bool FontParser::execute(Interpreter& impd, const String& instruction, const String& arguments) {
	const int foundInstruction = findIVGFontInstruction(instruction.size(), instruction.c_str());
	if (foundInstruction < 0) {
		return false;
	}
	
	ArgumentsContainer args(ArgumentsContainer::parse(impd, arguments));

	const IVGFontInstruction fontInstruction = static_cast<IVGFontInstruction>(foundInstruction);
	switch (fontInstruction) {
		case FONT_METRICS_INSTRUCTION: {
			if (metrics.upm != 0.0) {
				impd.throwRunTimeError("Duplicate \"metrics\" instruction in the font definition.");
			}

			metrics.upm = impd.toDouble(args.fetchRequired("upm"));
			metrics.ascent = impd.toDouble(args.fetchRequired("ascent"));
			metrics.descent = impd.toDouble(args.fetchRequired("descent"));
			const String* linegapString = args.fetchOptional("linegap");
			if (linegapString != 0) {
				metrics.linegap = impd.toDouble(*linegapString);
			}
			args.throwIfAnyUnfetched();

			if (metrics.upm <= 0.0 || metrics.ascent < 0 || metrics.descent > 0) {
				impd.throwRunTimeError("Invalid \"metrics\" instruction in the font definition.");
			}
			return true;
		}
		
		case FONT_GLYPH_INSTRUCTION: {
			Font::Glyph glyph;
			const UniString ws = impd.unescapeToUni(args.fetchRequired(0));
			if (ws.size() != 1) {
				impd.throwRunTimeError(String("Invalid glyph character \"") + convertUniToUTF8String(ws) + "\" (length must be 1).");
			}
			glyph.character = static_cast<UniChar>(ws[0]);
			glyph.advance = impd.toDouble(args.fetchRequired(1));
			glyph.svgPath = args.fetchRequired(2);
			args.throwIfAnyUnfetched();

			if (metrics.upm == 0.0) {
				impd.throwRunTimeError("Missing \"metrics\" block before the glyph instruction in the font definition.");
			}
			if (glyph.advance < 0.0) {
				impd.throwRunTimeError(String("Negative glyph advance \"")
						+ impd.toString(glyph.advance) + "\" in the font definition.");
			}
			if (!glyphs.insert(std::make_pair(glyph.character, glyph)).second) {
				impd.throwRunTimeError(String("Duplicate glyph definition for code point \"")
						+ impd.toString(static_cast<int>(glyph.character)) + "\" in the font definition.");
			}
			return true;
		}
		
		case FONT_KERN_INSTRUCTION: {
			const double adjust = impd.toDouble(args.fetchRequired(0));
			int i = 1;
			const String* s;
			while ((s = args.fetchOptional(i)) != 0) {
				const UniString a = impd.unescapeToUni(*s);
				const UniString b = impd.unescapeToUni(args.fetchRequired(i + 1));
				for (UniString::const_iterator itA = a.begin(); itA != a.end(); ++itA) {
					for (UniString::const_iterator itB = b.begin(); itB != b.end(); ++itB) {
						if (!kerningPairs.insert(std::make_pair(std::make_pair(*itA, *itB), adjust)).second) {
							impd.throwRunTimeError(String("Duplicate kerning pair \"")
									+ impd.toString(static_cast<int>(*itA)) + "\", \"" + impd.toString(static_cast<int>(*itB)) + "\" in the font definition.");
						}
					}
				}
				i += 2;
			}
			args.throwIfAnyUnfetched();
			return true;
		}
	}
	
	return false;
}

Font FontParser::finalizeFont() const {
	std::vector<Font::Glyph> glyphsVector;
	glyphsVector.reserve(glyphs.size());
	for (GlyphsMap::const_iterator it = glyphs.begin(); it != glyphs.end(); ++it) {
		glyphsVector.push_back(it->second);
	}

	std::vector<Font::KerningPair> kerningPairsVector;
	kerningPairsVector.reserve(kerningPairs.size());
	for (KerningPairsMap::const_iterator it = kerningPairs.begin(); it != kerningPairs.end(); ++it) {
		Font::KerningPair kerningPair;
		kerningPair.characters = it->first;
		kerningPair.adjust = it->second;
		kerningPairsVector.push_back(kerningPair);
	}

	return Font(metrics, glyphsVector, kerningPairsVector);
}

void FontParser::trace(Interpreter& interpreter, const WideString& s) {
	if (parentExecutor != 0) {
		parentExecutor->trace(interpreter, s);
	}
}

bool FontParser::progress(Interpreter& interpreter, int maxStatementsLeft) {
	return (parentExecutor != 0 ? parentExecutor->progress(interpreter, maxStatementsLeft) : true);
}

bool FontParser::load(Interpreter& interpreter, const WideString& filename, String& contents) {
	return (parentExecutor != 0 ? parentExecutor->load(interpreter, filename, contents) : false);
}

} // namespace IVG
