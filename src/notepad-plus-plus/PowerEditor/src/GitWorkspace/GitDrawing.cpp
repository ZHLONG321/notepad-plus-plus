// This file is part of Notepad++ and is distributed under GPL-3.0-or-later.
#include "GitControls.h"
#include <gdiplus.h>

#pragma comment(lib, "gdiplus.lib")

namespace GitWorkspace
{
	static bool graphicsReady()
	{
		struct GraphicsRuntime {
			ULONG_PTR token = 0;
			GraphicsRuntime() {
				Gdiplus::GdiplusStartupInput startup;
				if (Gdiplus::GdiplusStartup(&token, &startup, nullptr) != Gdiplus::Ok) token = 0;
			}
			~GraphicsRuntime() { if (token) Gdiplus::GdiplusShutdown(token); }
		};
		static const GraphicsRuntime runtime;
		return runtime.token != 0;
	}

	static Gdiplus::Color ink(COLORREF color, BYTE opacity = 255)
	{
		return Gdiplus::Color(opacity, GetRValue(color), GetGValue(color), GetBValue(color));
	}

	static void prepare(Gdiplus::Graphics& canvas, HDC dc)
	{
		// Preserve the invalidated strip when painting into a shared back buffer.
		RECT clip{};
		if (dc && GetClipBox(dc, &clip) != ERROR)
			canvas.SetClip(Gdiplus::Rect(clip.left, clip.top, clip.right - clip.left, clip.bottom - clip.top));
		canvas.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
		canvas.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
	}

	static void rounded(Gdiplus::GraphicsPath& path, float x, float y, float width, float height, float radius)
	{
		const auto d = (std::min)(2 * radius, (std::min)(width, height));
		if (d <= 0) return;
		path.StartFigure();
		path.AddArc(x, y, d, d, 180.f, 90.f);
		path.AddArc(x + width - d, y, d, d, 270.f, 90.f);
		path.AddArc(x + width - d, y + height - d, d, d, 0.f, 90.f);
		path.AddArc(x, y + height - d, d, d, 90.f, 90.f);
		path.CloseFigure();
	}

	void roundedFill(HDC dc, const RECT& rect, COLORREF color, int radius)
	{
		if (rect.right <= rect.left || rect.bottom <= rect.top) return;
		if (!graphicsReady() || radius <= 0) {
			Appearance::fill(dc, rect, color);
			return;
		}
		Gdiplus::Graphics canvas(dc);
		prepare(canvas, dc);
		Gdiplus::GraphicsPath path;
		rounded(path, float(rect.left), float(rect.top), float(rect.right - rect.left), float(rect.bottom - rect.top), float(radius));
		Gdiplus::SolidBrush fill(ink(color));
		canvas.FillPath(&fill, &path);
	}

	struct IconLayer {
		unsigned first, count;
		BYTE flags;
		Gdiplus::ARGB fill, stroke;
		float width;
	};

	struct Artwork { unsigned first, count; int size; };
	struct IconPair { Artwork light, dark; };

	// Original SVG paths are already in GDI+ point/type form. No file IO, SVG
	// parsing or font lookup is needed when a tree row or toolbar is repainted.
#include "GitIconData.inc"

	static const Artwork& artwork(Icon icon)
	{
		const auto& pair = svgArt[static_cast<size_t>(icon)];
		return NppDarkMode::isEnabled() ? pair.dark : pair.light;
	}

	static void paintSymbol(Gdiplus::Graphics& canvas, const Artwork& art, int x, int y, int size, COLORREF tint = CLR_INVALID)
	{
		canvas.TranslateTransform(float(x), float(y));
		const float scale = float(size) / art.size;
		canvas.ScaleTransform(scale, scale);
		const auto color = [tint](Gdiplus::ARGB original) {
			return tint == CLR_INVALID ? Gdiplus::Color(original) : ink(tint);
		};
		for (unsigned i = 0; i < art.count; ++i) {
			const auto& layer = svgLayers[art.first + i];
			Gdiplus::GraphicsPath path(svgPoints + layer.first, svgTypes + layer.first, layer.count,
				(layer.flags & 1) ? Gdiplus::FillModeAlternate : Gdiplus::FillModeWinding);
			if (layer.fill) {
				Gdiplus::SolidBrush brush(color(layer.fill));
				canvas.FillPath(&brush, &path);
			}
			if (layer.stroke) {
				Gdiplus::Pen pen(color(layer.stroke), layer.width);
				if (layer.flags & 2) pen.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
				if (layer.flags & 4) pen.SetLineJoin(Gdiplus::LineJoinRound);
				canvas.DrawPath(&pen, &path);
			}
		}
	}

	void drawIcon(HDC dc, const RECT& box, Icon icon, COLORREF tint)
	{
		if (icon == Icon::None || icon >= Icon::Count || !graphicsReady()) return;
		const auto& art = artwork(icon);
		const int size = (std::min)(pixels(art.size), static_cast<int>((std::min)(box.right - box.left, box.bottom - box.top)));
		if (size <= 0) return;
		Gdiplus::Graphics canvas(dc);
		prepare(canvas, dc);
		paintSymbol(canvas, art, (box.left + box.right - size) / 2, (box.top + box.bottom - size) / 2, size, tint);
	}

	static Icon checkIcon(int state, bool gutter)
	{
		if (gutter) return state == 0 ? Icon::GutterEmpty : state == 1 ? Icon::GutterPartial : Icon::GutterChecked;
		return state == 0 ? Icon::TreeEmpty : state == 1 ? Icon::TreePartial : Icon::TreeChecked;
	}

	void drawCheckBox(HDC dc, int x, int center, int state, bool gutter)
	{
		const auto icon = checkIcon(state, gutter);
		const int size = pixels(artwork(icon).size);
		const int top = center - size / 2;
		drawIcon(dc, {x, top, x + size, top + size}, icon);
	}

	void defineSelectionMarkers(HWND editor)
	{
		if (!graphicsReady()) return;
		const int size = pixels(artwork(Icon::GutterEmpty).size);
		SendMessageW(editor, SCI_RGBAIMAGESETWIDTH, size, 0);
		SendMessageW(editor, SCI_RGBAIMAGESETHEIGHT, size, 0);
		for (int state = 0; state < 3; ++state) {
			std::vector<unsigned char> rgba(size * size * 4);
			{
				Gdiplus::Bitmap bitmap(size, size, size * 4, PixelFormat32bppARGB, rgba.data());
				Gdiplus::Graphics canvas(&bitmap);
				prepare(canvas, nullptr);
				paintSymbol(canvas, artwork(checkIcon(state, true)), 0, 0, size);
			}
			// GDI+ stores BGRA in memory, Scintilla expects straight RGBA.
			for (size_t i = 0; i < rgba.size(); i += 4) std::swap(rgba[i], rgba[i + 2]);
			for (const int first : {1, 4}) {
				SendMessageW(editor, SCI_MARKERDEFINE, first + state, SC_MARK_RGBAIMAGE);
				SendMessageW(editor, SCI_MARKERDEFINERGBAIMAGE, first + state, reinterpret_cast<LPARAM>(rgba.data()));
			}
		}
	}

	void graphEdge(HDC dc, COLORREF color, int x1, int y1, int x2, int y2, bool dotted, bool outline)
	{
		if (!graphicsReady()) return;
		Gdiplus::Graphics canvas(dc);
		prepare(canvas, dc);
		const auto width = float(pixels(dotted ? 1 : 2) + (outline ? 2 * pixels(1) : 0));
		Gdiplus::Pen pen(ink(color), width);
		pen.SetStartCap(Gdiplus::LineCapRound);
		pen.SetEndCap(Gdiplus::LineCapRound);
		if (dotted) {
			// GDI+ measures dashes in pen widths. Use the same pixel positions
			// for the two strokes, even though the outline is thicker.
			const auto length = float(pixels(2)) / width;
			const Gdiplus::REAL pattern[]{length, length};
			pen.SetDashPattern(pattern, 2);
		}
		canvas.DrawLine(&pen, x1, y1, x2, y2);
	}

	void graphNode(HDC dc, COLORREF color, int x, int y, bool outline)
	{
		if (!graphicsReady()) return;
		Gdiplus::Graphics canvas(dc);
		prepare(canvas, dc);
		const int radius = pixels(4) + (outline ? pixels(1) : 0);
		Gdiplus::SolidBrush fill(ink(color));
		canvas.FillEllipse(&fill, x - radius, y - radius, radius * 2, radius * 2);
	}

	// Only the curved edges need coverage blending. Keep straight bands aligned
	// with the exact row bounds, including when the two sides are scrolled.
	void changeBand(HDC dc, int left, int right, int a, int b, int c, int d, COLORREF color)
	{
		if (a == c && b == d) {
			Appearance::fill(dc, {left, a, right, b}, color);
			return;
		}
		const int middle = (left + right) / 2;
		if (graphicsReady()) {
			Gdiplus::Graphics canvas(dc);
			prepare(canvas, dc);
			Gdiplus::GraphicsPath path;
			path.AddBezier(left, a, middle, a, middle, c, right, c);
			path.AddLine(right, c, right, d);
			path.AddBezier(right, d, middle, d, middle, b, left, b);
			path.CloseFigure();
			Gdiplus::SolidBrush fill(ink(color));
			if (canvas.FillPath(&fill, &path) == Gdiplus::Ok) return;
		}
		const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
		const auto old = SetDCBrushColor(dc, color);
		const auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
		BeginPath(dc);
		MoveToEx(dc, left, a, nullptr);
		const POINT upper[]{{middle, a}, {middle, c}, {right, c}};
		PolyBezierTo(dc, upper, 3);
		LineTo(dc, right, d);
		const POINT lower[]{{middle, d}, {middle, b}, {left, b}};
		PolyBezierTo(dc, lower, 3);
		CloseFigure(dc); EndPath(dc); FillPath(dc);
		SelectObject(dc, pen); SetDCBrushColor(dc, old); SelectObject(dc, brush);
	}
}
