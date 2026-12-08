#include "graphics/GraphicsThumbnail.h"
#include "graphics/GraphicsCompatibility.h"
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
#include "compositor/CompositorOverlayRaster.h"
#elif !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_METAL
#include "compositor/CoreTextThumbnail.h"
#endif
#include "modules/ProgramFramePreview.h"
#include <cmath>
#include <algorithm>
#include <tuple>

namespace corevideo::graphics {
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && (COREVIDEO_WITH_D3D11 || COREVIDEO_WITH_METAL)
namespace {
// The library thumbnail's overlay and size, shared by the D3D11 and Metal
// branches (Metal graphics G5; folded in the Windows session). Only the raster
// call and the `backend` label differ by platform.
struct ThumbnailInput {
  modules::CompositorOverlayContent overlay;
  int width = 0, height = 0;
};

ThumbnailInput thumbnailInput(const std::string& id, const std::shared_ptr<const GraphicsTemplate>& definition, const rpc::Json& palette) {
  ThumbnailInput out;
  auto& overlay = out.overlay;
  overlay.text="Example guest";overlay.title="Producer";overlay.keyPhase="on-air";overlay.keyProgress=1;
  overlay.appearance=defaultAppearance(id);overlay.fontFamily=overlay.appearance.fontFamily;
  double width=overlay.appearance.width*1920;
  double height=overlay.appearance.nameSize+overlay.appearance.titleSize+overlay.appearance.padding*3;
  if(definition) {
    auto input=std::make_shared<GraphicsTemplateInput>();input->definition=definition;input->fields=definition->defaultFields();
    auto fields=input->fields.asObject();
    if(const auto found=fields.find("name");found!=fields.end() && found->second.isString() && found->second.asString().empty()) fields["name"]="Example guest";
    input->fields=std::move(fields);
    const auto& a=overlay.appearance;
    input->brand=graphicsBrand(a,a.backgroundColor,definition->assets().count("logo")!=0,palette);
    overlay.graphicsTemplate=std::move(input);width=definition->width();height=definition->height();
  }
  std::tie(out.width,out.height)=graphicsThumbnailSize(width,height,320,180);
  return out;
}

// A row thumbnail: the row's own resolved input (or compatibility look) in a
// maxWidth x maxHeight box. Same overlay shape as the library thumbnail.
ThumbnailInput instanceThumbnailInput(const std::shared_ptr<const GraphicsTemplateInput>& input, const compositor::LowerThirdAppearance& appearance,
    const std::string& name, const std::string& title, int maxWidth, int maxHeight) {
  ThumbnailInput out;
  auto& overlay = out.overlay;
  overlay.text=name;overlay.title=title;overlay.keyPhase="on-air";overlay.keyProgress=1;
  overlay.appearance=appearance;overlay.fontFamily=appearance.fontFamily;
  double width=appearance.width*1920;
  double height=appearance.nameSize+appearance.titleSize+appearance.padding*3;
  if(input && input->definition) {overlay.graphicsTemplate=input;width=input->definition->width();height=input->definition->height();}
  std::tie(out.width,out.height)=graphicsThumbnailSize(width,height,maxWidth,maxHeight);
  return out;
}

// The one platform-specific step: rasterize a ThumbnailInput to PNG.
std::vector<uint8_t> rasterizeThumbnail(const ThumbnailInput& input, std::string& warning, const char*& backend) {
#if COREVIDEO_WITH_D3D11
  backend="d3d11-native";
  modules::CompositorOverlayRaster raster;
  return raster.thumbnailPng(input.overlay,input.width,input.height,warning);
#else
  backend="metal-native";
  return modules::coreTextThumbnailPng(input.overlay,input.width,input.height,warning);
#endif
}

rpc::Json thumbnailResult(const std::vector<uint8_t>& png, const std::string& warning, int w, int h, const char* backend) {
  if(png.empty()) return rpc::Json::Object{{"state","unavailable"},{"reason",warning},{"backend",backend}};
  return rpc::Json::Object{{"state","ready"},{"reason",warning},{"backend",backend},{"appearance","reference"},
    {"width",w},{"height",h},{"pngBase64",modules::base64Encode(png.data(),png.size())}};
}
}  // namespace
#endif

std::pair<int, int> graphicsThumbnailSize(double width, double height, int maxWidth, int maxHeight) {
  const double scale=std::min(double(maxWidth)/width,double(maxHeight)/height);
  return {std::max(1,int(std::lround(width*scale))),std::max(1,int(std::lround(height*scale)))};
}

rpc::Json renderGraphicsThumbnail(const std::string& id,std::shared_ptr<const GraphicsTemplate> definition,const rpc::Json& palette) {
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && (COREVIDEO_WITH_D3D11 || COREVIDEO_WITH_METAL)
  const auto input=thumbnailInput(id,definition,palette);
  std::string warning;const char* backend="";
  auto png=rasterizeThumbnail(input,warning,backend);
  return thumbnailResult(png,warning,input.width,input.height,backend);
#else
  (void)id;(void)definition;(void)palette;
  return rpc::Json::Object{{"state","unsupported"},{"reason","Native library thumbnails are not available on this backend."}};
#endif
}

GraphicsThumbnailPng renderGraphicsInstanceThumbnail(std::shared_ptr<const GraphicsTemplateInput> input,
    const compositor::LowerThirdAppearance& appearance, const std::string& name, const std::string& title, int maxWidth, int maxHeight) {
  GraphicsThumbnailPng out;
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && (COREVIDEO_WITH_D3D11 || COREVIDEO_WITH_METAL)
  const auto box=instanceThumbnailInput(input,appearance,name,title,maxWidth,maxHeight);
  const char* backend="";
  out.png=rasterizeThumbnail(box,out.warning,backend);
  out.backend=backend;out.width=box.width;out.height=box.height;out.supported=true;
#else
  (void)input;(void)appearance;(void)name;(void)title;(void)maxWidth;(void)maxHeight;
  out.warning="Native library thumbnails are not available on this backend.";
#endif
  return out;
}
}
