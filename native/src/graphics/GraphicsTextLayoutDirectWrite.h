#pragma once
// Shared by the Program raster and private copy-fit checks. Keep shaping,
// trimming, wrapping and the line height identical to the pixels on air.
#include "graphics/GraphicsFontsDirectWrite.h"
#include "graphics/GraphicsTemplate.h"
#include <dwrite_1.h>
#include <algorithm>

namespace corevideo::graphics {
inline bool layoutGraphicsText(IDWriteFactory* factory, const DirectWriteGraphicsFont& font,
    const GraphicsPrimitive& p, const std::wstring& text, modules::ComPtrLite<IDWriteTextLayout>& layout) {
  modules::ComPtrLite<IDWriteTextFormat> format;
  if (!factory || !font.available() || FAILED(factory->CreateTextFormat(font.family.c_str(), font.collection.get(),
      DWRITE_FONT_WEIGHT(p.fontWeight), p.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
      DWRITE_FONT_STRETCH_NORMAL, float(p.fontSize), L"", format.put()))) return false;
  const auto alignment = p.align == "center" ? DWRITE_TEXT_ALIGNMENT_CENTER :
      p.align == "right" ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING;
  const float pitch = float(p.fontSize * p.lineHeight);
  if (FAILED(format->SetTextAlignment(alignment)) || FAILED(format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR)) ||
      FAILED(format->SetWordWrapping(p.overflow == "wrap-then-ellipsis" ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP)) ||
      FAILED(factory->CreateTextLayout(text.data(), UINT32(text.size()), format.get(), float(p.box.width),
          float(std::min(p.box.height, double(pitch) * p.maxLines)), layout.put()))) return false;
  modules::ComPtrLite<IDWriteInlineObject> ellipsis;
  DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
  if (FAILED(layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, pitch, float(p.fontSize * .8))) ||
      FAILED(factory->CreateEllipsisTrimmingSign(format.get(), ellipsis.put())) || FAILED(layout->SetTrimming(&trim, ellipsis.get()))) return false;
  if (p.letterSpacing == 0) return true;
  modules::ComPtrLite<IDWriteTextLayout1> spaced;
  return SUCCEEDED(layout->QueryInterface(__uuidof(IDWriteTextLayout1), reinterpret_cast<void**>(spaced.put()))) &&
      SUCCEEDED(spaced->SetCharacterSpacing(0.f, float(p.letterSpacing), 0.f, DWRITE_TEXT_RANGE{0, UINT32(text.size())}));
}
}  // namespace corevideo::graphics
