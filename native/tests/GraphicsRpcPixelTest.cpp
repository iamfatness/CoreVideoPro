#include "GraphicsMotionFixture.h"
#include "core/MediaCore.h"
#include "core/CaptureDeviceSource.h"
#include "rpc/JsonRpcServer.h"
#include "gtest/gtest.h"
#include "contracts/Lifecycle.h"
#include "graphics/GraphicsResourceBudget.h"
#include "graphics/GraphicsTemplate.h"
#include "GraphicsAssetFixture.h"
#include "modules/ProgramFramePreview.h"
#include "compositor/TilesPlanAnimation.h"
#include <functional>
#include <tuple>
#include <algorithm>
#include <array>
#include <chrono>
#include <thread>

// Runs on every GPU compositor that supports graphics instances: D3D11 on
// Windows and, since Metal graphics backend G2, Metal on macOS. Tests that open
// a DXGI shared handle (the private preview) stay D3D11-only until G6.
// Thumbnails run on both since G5, through a raster-neutral helper.
#if COREVIDEO_WITH_D3D11 || COREVIDEO_WITH_METAL
#include <filesystem>
#include <fstream>
#include <cstdlib>
#if COREVIDEO_WITH_D3D11
#include <d3d11.h>
#include "compositor/ComPtrLite.h"
#include "compositor/CompositorOverlayRaster.h"
#include "modules/D3DVideoFrame.h"
#else
#include "compositor/CoreTextThumbnail.h"
#endif

namespace {
// The library thumbnail on this platform's native raster.
std::vector<uint8_t> nativeThumbnail(const corevideo::modules::CompositorOverlayContent& overlay, int width, int height,
                                     std::string& error) {
#if COREVIDEO_WITH_D3D11
  return corevideo::modules::CompositorOverlayRaster{}.thumbnailPng(overlay, width, height, error);
#else
  return corevideo::modules::coreTextThumbnailPng(overlay, width, height, error);
#endif
}
std::unique_ptr<corevideo::modules::ICompositor> createGraphicsTestCompositor() {
#if COREVIDEO_WITH_D3D11
  return corevideo::modules::createD3D11Compositor();
#else
  return corevideo::modules::createMetalCompositor();
#endif
}
}  // namespace

#if COREVIDEO_WITH_D3D11
TEST(GraphicsRpcPixel, PrivateGraphicsPreviewRequiresExplicitNullAppearanceAndProducesChangingPixels) {
  using corevideo::rpc::Json;
  using corevideo::modules::ComPtrLite;
  ComPtrLite<ID3D11Device> device; ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
      nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,context.put())));
#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS
  // Optional authoring artifact generation from managed starter fixtures. This
  // does not replace the unconditional RPC/shared-pixel assertions below.
  if(const auto* fixturePath=std::getenv("COREVIDEO_GRAPHICS_STARTER_FIXTURES")) {
    const auto* outputPath=std::getenv("COREVIDEO_GRAPHICS_STARTER_ASSET_DIR");ASSERT_TRUE(outputPath);
    std::ifstream input(fixturePath,std::ios::binary);ASSERT_TRUE(input.good());
    const std::string text((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
    const auto rows=Json::parse(text);ASSERT_TRUE(rows && rows->isArray());ASSERT_EQ(rows->asArray().size(),4u);
    std::filesystem::create_directories(outputPath);
    corevideo::graphics::GraphicsInstances graphics{"starter-artifacts"};
    for(const auto& row:rows->asArray()) {
      const auto id=row.getString("id");ASSERT_TRUE(id=="interview" || id=="panel" || id=="webinar" || id=="branded");
      ASSERT_TRUE(row.get("graphics"));const auto overlay=graphics.authoringPreview(*row.get("graphics"));ASSERT_TRUE(overlay);
      const auto& a=overlay->appearance;const auto scale=320./(a.width*1920.);
      const int height=std::max(1,int(std::lround((a.nameSize+a.titleSize+a.padding*3)*scale)));
      corevideo::modules::CompositorOverlayRaster raster;std::string warning;
      const auto png=raster.thumbnailPng(*overlay,320,height,warning);ASSERT_GT(png.size(),100u) << warning;
      std::ofstream output(std::filesystem::path(outputPath)/(id+".png"),std::ios::binary|std::ios::trunc);
      output.write(reinterpret_cast<const char*>(png.data()),png.size());ASSERT_TRUE(output.good());
    }
  }
#endif
  for (const auto& templateId : {"minimal-accent", "centered-title"}) {
    auto modules=corevideo::modules::createStubModules(); modules.compositor=corevideo::modules::createD3D11Compositor();
    ASSERT_TRUE(modules.compositor && modules.compositor->supportsGradePreview());
    corevideo::core::MediaCore core(std::move(modules)); corevideo::rpc::JsonRpcServer server(core);
    const auto capture=[&](int revision,const std::string& text) {
      const bool title=std::string(templateId)=="centered-title";
      Json::Object fields=title?Json::Object{{"heading",text},{"subtitle","Private sample"}}:Json::Object{{"name",text},{"title","Host"}};
      Json::Object preview{{"graphics",Json::Object{{"templateId",templateId},{"templateVersion",1},{"fields",std::move(fields)},{"style",Json::Object{}}}}};
      Json::Object request{{"id","private-preview"},{"type","set-grade-preview"},{"instanceId","private-canvas"},
          {"sourceId","preview:lower-third"},{"revision",revision},{"enabled",true},{"lowerThirdPreview",preview}};
      // The old shell transport dropped this null. Native correctly refuses
      // that incomplete envelope; do not weaken identity/revision validation.
      EXPECT_FALSE(server.handle(request).get("ok")->asBool());
      preview["appearance"]=Json{}; request["lowerThirdPreview"]=std::move(preview);
      auto accepted = server.handle(request);
      const auto admissionDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      while (!accepted.get("ok")->asBool() && accepted.get("error") &&
          accepted.get("error")->getString("code") == "grade-preview-overloaded" &&
          std::chrono::steady_clock::now() < admissionDeadline) {
        // The same valid revision can encounter bounded compiler admission.
        // Protocol errors must fail immediately; only explicit backpressure retries.
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        accepted = server.handle(request);
      }
      ASSERT_TRUE(accepted.get("ok")->asBool()) << templateId << ": " << accepted.stringify();
      Json event;
      const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(3);
      do {
        const auto response=server.handle(Json::Object{{"id","preview-tick"},{"type","media-core-sync"},{"commands",Json::Array{}}});
        ASSERT_TRUE(response.get("ok")->asBool());
        ASSERT_TRUE(response.get("snapshot")->get("graphics")->get("instances")->asArray().empty());
        for (const auto& item:core.drainGradePreviewEvents())
          if(item.getString("status")=="ready" && item.getNumber("revision")==revision && item.get("texture")) event=item;
        if(event.get("texture")) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      } while(std::chrono::steady_clock::now()<limit);
      ASSERT_TRUE(event.get("texture")!=nullptr) << templateId;
      const auto handle=event.get("texture")->getString("sharedHandleHex"); ASSERT_FALSE(handle.empty());
      ComPtrLite<ID3D11Texture2D> texture,staging; ComPtrLite<IDXGIKeyedMutex> mutex;
      ASSERT_TRUE(SUCCEEDED(device->OpenSharedResource(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::stoull(handle,nullptr,0))),
          __uuidof(ID3D11Texture2D),reinterpret_cast<void**>(texture.put()))));
      ASSERT_TRUE(SUCCEEDED(texture->QueryInterface(__uuidof(IDXGIKeyedMutex),reinterpret_cast<void**>(mutex.put()))));
      ASSERT_EQ(mutex->AcquireSync(1,100),S_OK);
      D3D11_TEXTURE2D_DESC desc{};texture->GetDesc(&desc);desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=desc.MiscFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
      ASSERT_TRUE(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,staging.put())));
      context->CopyResource(staging.get(),texture.get());context->Flush();mutex->ReleaseSync(0);
      D3D11_MAPPED_SUBRESOURCE mapped{};ASSERT_TRUE(SUCCEEDED(context->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped)));
      std::vector<uint8_t> pixels(size_t(desc.Width)*desc.Height*4);
      for(unsigned y=0;y<desc.Height;++y) std::copy_n(static_cast<const uint8_t*>(mapped.pData)+y*mapped.RowPitch,desc.Width*4,pixels.data()+size_t(y)*desc.Width*4);
      context->Unmap(staging.get(),0);return pixels;
    };
    const auto first=capture(1,"Alex Rivera"); const auto edited=capture(2,"MMMMMMMMMMMM");
    ASSERT_EQ(first.size(),edited.size()); size_t changed=0;
    for(size_t i=0;i<first.size();i+=4) if(!std::equal(first.begin()+i,first.begin()+i+3,edited.begin()+i))++changed;
    EXPECT_GT(changed,32u) << templateId;
  }
}
#endif  // COREVIDEO_WITH_D3D11 (private preview)

TEST(GraphicsCompositionPixel, ReviewedSocialCardsRenderOnlyOnExplicitShowAndRetire) {
  using corevideo::rpc::Json;
  for (const auto& templateId : {std::string("youtube-chat-card"), std::string("twitch-chat-card")}) {
  double now = 0;
  corevideo::graphics::GraphicsInstances graphics{"test-core", [&] { return now; }};
  auto compositor = createGraphicsTestCompositor();
  ASSERT_TRUE(compositor);
  std::ifstream file(std::filesystem::path(COREVIDEO_REPO_ROOT) / "contracts" / "graphics-social" / (templateId + ".json"));
  ASSERT_TRUE(file.good());
  const std::string manifest((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object body, const std::string& client = "graphics-social-review") {
    body["schemaVersion"] = 1; body["coreEpoch"] = "test-core"; body["clientId"] = client;
    body["requestId"] = "social-pixel-" + std::to_string(++sequence); body["instanceId"] = "social-review-pixel";
    body["expectedRevision"] = 1;
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(body)}});
  };
  const auto render = [&](bool preview = false) {
    corevideo::modules::CompositorRenderPlan plan; plan.width = 320; plan.height = 180;
    corevideo::modules::CompositorRenderPlanLayer background;
    background.kind = "background"; background.hasFillColor = true; background.fillColor = "#07111A";
    plan.layers.push_back(background);
    graphics.append(plan, preview);
    auto frame = compositor->render(plan, {});
    if (!preview) graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto advance = [&](const auto& complete) {
    for (int step = 0; step < 600 && !complete(); ++step) { render(); std::this_thread::yield(); }
    return complete();
  };
  const auto installed = [&] {
    const auto& templates = graphics.snapshot().get("templates")->asArray();
    return std::any_of(templates.begin(), templates.end(), [&](const auto& row) { return row.getString("templateId") == templateId; });
  };
  const auto instance = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  const auto baseline = render();
  ASSERT_EQ(320u * 180 * 4, baseline.size());
  ASSERT_TRUE(command("graphics-template-install", {{"manifest", manifest}}));
  ASSERT_TRUE(advance(installed));
  ASSERT_TRUE(command("graphics-instance-create", {{"templateId", templateId}, {"templateVersion", 1},
    {"scope", "global"}, {"fields", Json::Object{{"author", "Reviewed author"}, {"message", "Reviewed message"}}}}));
  ASSERT_TRUE(command("graphics-instance-cue", {{"rideTake", false}}));
  ASSERT_TRUE(advance([&] { return instance().getNumber("cueRevision") == 1; }));
  EXPECT_EQ(baseline, render(true));
  graphics.promoteCuedForTake();
  EXPECT_FALSE(command("graphics-instance-trigger", {{"action", "show"}, {"target", "cue"}}, "generic-control"));
  EXPECT_EQ(baseline, render());

  ASSERT_TRUE(command("graphics-instance-trigger", {{"action", "show"}, {"target", "cue"}}));
  ASSERT_TRUE(advance([&] { return instance().getNumber("firstDrawSubmittedFrame") > 0; }));
  EXPECT_EQ("Reviewed author", instance().get("programFields")->getString("author"));
  EXPECT_EQ("Reviewed message", instance().get("programFields")->getString("message"));
  const auto pixels = render();
  ASSERT_EQ(baseline.size(), pixels.size());
#if COREVIDEO_WITH_METAL
  // Core Text does not hint. The card's 22-unit source line is 3.7 px tall on
  // this 320x180 canvas; DirectWrite snaps its stems to whole pixels, Core
  // Text spreads them (peak coverage ~0.6 even with small-text smoothing), so
  // the pink never passes 140 over the dark plate. Same rows, same hue test, a
  // lower brightness floor; the plate (r=20) and white text (r>g+24 false)
  // still cannot pass it. Cross-rasterizer parity is measured by G4.
  constexpr int accentFloor = 110;
#else
  constexpr int accentFloor = 140;
#endif
  const auto ink = [&](int y0, int y1, bool accent) {
    int count = 0;
    for (int y = y0; y < y1; ++y) for (int x = 29; x < 200; ++x) {
      const auto at = (y * 320 + x) * 4;
      const int b = pixels[at], g = pixels[at + 1], r = pixels[at + 2];
      if (accent ? r > accentFloor && r > g + 24 : b > 155 && g > 155 && r > 155) ++count;
    }
    return count;
  };
  EXPECT_GT(ink(135, 142, true), 6) << "source line";
  EXPECT_GT(ink(142, 150, false), 6) << "author line";
  EXPECT_GT(ink(150, 163, false), 6) << "message line";
  // The moderation owner clears an on-air card through this same command.
  ASSERT_TRUE(command("graphics-instance-trigger", {{"action", "clear"}}));
  EXPECT_EQ(baseline, render());
  ASSERT_TRUE(command("graphics-instance-cue", {{"rideTake", false}}));
  ASSERT_TRUE(advance([&] { return instance().getNumber("cueRevision") == 1; }));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"action", "show"}, {"target", "cue"}}));
  EXPECT_NE(baseline, render());
  now = 15000;
  EXPECT_EQ(baseline, render());
  EXPECT_TRUE(graphics.snapshot().get("instances")->asArray().empty());
  }
}

TEST(GraphicsCompositionPixel, LocalScreenCaptureDrawFactsHonorPresentationSuppression) {
  auto compositor=createGraphicsTestCompositor();ASSERT_TRUE(compositor);
  corevideo::modules::VideoFrame image;image.participantId="capture:screen:0";image.sourceGeneration=7;
  image.width=image.pixelWidth=image.height=image.pixelHeight=1;image.pixelStride=4;
  image.pixels=std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20,40,100,255});
  corevideo::modules::CompositorRenderPlan plan;plan.width=320;plan.height=180;plan.observeGraphicsSubjects=true;
  corevideo::modules::CompositorRenderPlanLayer video;video.kind="participant-video";video.sourceId=image.participantId;video.participantId=image.participantId;plan.layers.push_back(video);
  const auto output=compositor->render(plan,{image});
  EXPECT_TRUE(std::any_of(output.graphicsFacts.begin(),output.graphicsFacts.end(),[](const auto& fact){
    return fact.instanceId=="source:capture:screen:0" && fact.revision==7 && fact.state=="share-draw-submitted";
  }));
  EXPECT_FALSE(std::any_of(output.graphicsFacts.begin(),output.graphicsFacts.end(),[](const auto& fact){return fact.state=="source-draw-submitted";}));
}

TEST(GraphicsCompositionPixel, LocalCameraAndScreenLowerThirdsDrawAndRejectStaleSourcePixels) {
  using corevideo::rpc::Json;
  for (const auto& id : {"capture:camera", "capture:screen:2"}) {
    corevideo::graphics::GraphicsInstances state{"test-core"};
    corevideo::core::CaptureDeviceSource source(id, 2, 2);
    corevideo::modules::VideoFrame image; image.participantId=id; image.width=image.pixelWidth=2; image.height=image.pixelHeight=2; image.pixelStride=8;
    image.pixels=std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{100,40,20,255,100,40,20,255,100,40,20,255,100,40,20,255});
    source.setLatest(image); auto frames=source.poll(0).video; state.observeSources({},0,frames);
    auto compositor=createGraphicsTestCompositor(); ASSERT_TRUE(compositor); int sequence=0;
    auto basePlan=[&] {
      corevideo::modules::CompositorRenderPlan plan;plan.width=320;plan.height=180;
      corevideo::modules::CompositorRenderPlanLayer video;video.layerId="camera";video.sourceId=id;video.participantId=id;
      video.kind=std::string(id).find("screen:")!=std::string::npos?"screen-share":"participant-video";plan.layers.push_back(video);return plan;
    };
    auto render=[&](bool preview) {
      auto plan=basePlan();state.append(plan,preview,frames);auto result=compositor->render(plan,frames);if(!preview)state.observe(result);return result.preview.bgra;
    };
    const auto baseline=render(false); ASSERT_EQ(320u*180*4,baseline.size());
    auto command=[&](const std::string& type,Json::Object fields) {
      fields["schemaVersion"]=1;fields["coreEpoch"]="test-core";fields["clientId"]="local-pixel";fields["instanceId"]="local";
      fields["requestId"]="local-"+std::to_string(++sequence);fields["expectedRevision"]=1;
      return state.apply(Json::Object{{"type",type},{"graphics",std::move(fields)}});
    };
    const auto binding=*state.snapshot().get("sources")->asArray().front().get("identity");
    ASSERT_TRUE(command("graphics-instance-create",{{"templateId","compact-solid"},{"templateVersion",1},{"scope","global"},
      {"binding",binding},{"fields",Json::Object{{"name","LOCAL CAMERA"},{"title","Operator text"}}},
      {"animations",Json::Object{{"in",Json::Object{{"type","none"}}}}}}));
    ASSERT_TRUE(command("graphics-instance-cue",{})); ASSERT_TRUE(command("graphics-instance-trigger",{{"action","show"}}));
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(state.snapshot().get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame")==0 && std::chrono::steady_clock::now()<until) {render(false);std::this_thread::sleep_for(std::chrono::milliseconds(2));}
    ASSERT_GT(state.snapshot().get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame"),0) << id;
    EXPECT_NE(baseline,render(false)); EXPECT_NE(baseline,render(true));
    auto wrong=frames;wrong.front().sourceGeneration++;
    auto plan=basePlan();state.append(plan,false,wrong);
    EXPECT_EQ(baseline,compositor->render(plan,wrong).preview.bgra);
    // A late replacement after plan assembly must also fail the actual textured-draw fence.
    plan=basePlan();state.append(plan,false,frames);
    EXPECT_EQ(baseline,compositor->render(plan,wrong).preview.bgra);
    source.clearVideo();source.setLatest(image);frames=source.poll(0).video;state.observeSources({},0,frames);
    EXPECT_EQ(0,state.snapshot().get("instances")->asArray().front().getNumber("programRevision"));
    EXPECT_EQ(baseline,render(false));
  }
}

TEST(GraphicsCompositionPixel, EveryCuratedLookReachesActualNativeProgramPixels) {
  using corevideo::rpc::Json;
  for (const auto& definition:corevideo::graphics::GraphicsTemplate::curated()) {
    double now=0; corevideo::graphics::GraphicsInstances state{"test-core",[&]{return now;}};
    auto compositor=createGraphicsTestCompositor(); ASSERT_TRUE(compositor); int sequence=0;
    const auto command=[&](const std::string& type,Json::Object fields) {
      fields["schemaVersion"]=1; fields["coreEpoch"]="test-core"; fields["clientId"]="curated-qa"; fields["instanceId"]="featured";
      fields["requestId"]="curated-"+std::to_string(++sequence); fields["expectedRevision"]=1;
      return state.apply(Json::Object{{"type",type},{"graphics",std::move(fields)}});
    };
    const auto render=[&] {
      corevideo::modules::CompositorRenderPlan plan; plan.width=640; plan.height=360;
      corevideo::modules::CompositorRenderPlanLayer background; background.kind="background"; background.hasFillColor=true; background.fillColor="#203060";
      plan.layers.push_back(background); state.append(plan,false); auto frame=compositor->render(plan,{}); state.observe(frame); return frame.preview.bgra;
    };
    const auto baseline=render();
    ASSERT_TRUE(command("graphics-instance-create",{{"templateId",definition->id()},{"templateVersion",1},{"scope","global"},{"fields",definition->id()=="corporate-lower-third" ? Json{Json::Object{{"name","Ada"},{"title","Engineer"}}} : definition->defaultFields()}}));
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    bool requested=false; std::vector<uint8_t> pixels;
    do {
      render(); const auto row=state.snapshot().get("instances")->asArray().front();
      if(!requested && row.getString("preparation")!="waiting-clock") { ASSERT_TRUE(command("graphics-instance-trigger",{{"action","show"}})); requested=true; }
      now+=16.667; pixels=render();
      if(row.getNumber("firstDrawSubmittedFrame")>0 && now>1500) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    } while(std::chrono::steady_clock::now()<until);
    ASSERT_EQ(baseline.size(),pixels.size()); ASSERT_FALSE(pixels.empty());
    size_t changed=0; for(size_t i=0;i<pixels.size();i+=4) if(!std::equal(pixels.begin()+i,pixels.begin()+i+3,baseline.begin()+i)) ++changed;
    EXPECT_GT(changed,32u); EXPECT_GT(state.snapshot().get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame"),0.);
  }
}

TEST(GraphicsCompositionPixel, VerifiedLogoInCompatibilityLookChangesActualProgramAndPrivatePreviewUsesSameBytes) {
 using corevideo::rpc::Json;corevideo::graphics::GraphicsInstances graphics{"test-core"};auto compositor=createGraphicsTestCompositor();ASSERT_TRUE(compositor);
 int sequence=0;const auto command=[&](const std::string& type,Json::Object body) {body["schemaVersion"]=1;body["coreEpoch"]="test-core";body["clientId"]="logo-compat-qa";body["requestId"]="logo-"+std::to_string(++sequence);body["instanceId"]="logo";if(!body.count("expectedRevision")) body["expectedRevision"]=1;return graphics.apply(Json::Object{{"type",type},{"graphics",body}});};
 const auto row=[&]() -> const Json& {return graphics.snapshot().get("instances")->asArray().front();};
 const auto render=[&] {corevideo::modules::CompositorRenderPlan plan;plan.width=640;plan.height=360;graphics.append(plan,false);auto frame=compositor->render(plan,{});graphics.observe(frame);return frame.preview.bgra;};
 ASSERT_TRUE(command("graphics-instance-create",{{"templateId","compact-solid"},{"templateVersion",1},{"scope","global"},{"fields",Json::Object{{"name","Guest"}}}}));ASSERT_TRUE(command("graphics-instance-trigger",{{"action","show"}}));
 const auto until=[&](uint64_t revision) {const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);while((row().getNumber("programRevision")!=revision || row().getNumber("firstDrawSubmittedFrame")==0) && std::chrono::steady_clock::now()<end) {render();std::this_thread::sleep_for(std::chrono::milliseconds(2));}return row().getNumber("programRevision")==revision && row().getNumber("firstDrawSubmittedFrame")>0;};
 ASSERT_TRUE(until(1));const auto clean=render();
 Json image=Json::Object{{"templateId","corner-logo"},{"templateVersion",1},{"assetId","logo"}};
 ASSERT_TRUE(command("graphics-instance-update",{{"target","program"},{"image",image}}));ASSERT_TRUE(until(2));EXPECT_NE(clean,render());
 const auto privateContent=graphics.authoringPreview(Json::Object{{"templateId","compact-solid"},{"templateVersion",1},{"fields",Json::Object{{"name","Guest"}}},{"image",image}});
 ASSERT_TRUE(privateContent);corevideo::modules::CompositorRenderPlan plan;plan.width=640;plan.height=360;graphics.append(plan,false);ASSERT_EQ(plan.layers.size(),1u);
 EXPECT_EQ(privateContent->graphicsImage,plan.layers[0].overlay.graphicsImage);EXPECT_TRUE(privateContent->graphicsImage);
}

TEST(GraphicsCompositionPixel, ClockTicksAdoptPreparedDigitsWithoutBlankingProgramOrChangingEditRevision) {
  using corevideo::rpc::Json;
  double now=0; corevideo::graphics::GraphicsInstances state{"test-core",[&]{return now;}};
  auto compositor=createGraphicsTestCompositor(); ASSERT_TRUE(compositor); int sequence=0;
  const auto command=[&](const std::string& type,Json::Object fields) {
    fields["schemaVersion"]=1; fields["coreEpoch"]="test-core"; fields["clientId"]="clock-pixel-qa"; fields["instanceId"]="clock";
    fields["requestId"]="clock-pixel-"+std::to_string(++sequence); fields["expectedRevision"]=1;
    return state.apply(Json::Object{{"type",type},{"graphics",std::move(fields)}});
  };
  const auto render=[&] {
    corevideo::modules::CompositorRenderPlan plan; plan.width=640; plan.height=360;
    corevideo::modules::CompositorRenderPlanLayer background; background.kind="background"; background.hasFillColor=true; background.fillColor="#203060";
    plan.layers.push_back(background); state.append(plan,false); auto frame=compositor->render(plan,{}); state.observe(frame); now+=16.667; return frame.preview.bgra;
  };
  const auto baseline=render(); ASSERT_TRUE(command("graphics-instance-create",{{"templateId","clock-panel"},{"templateVersion",1},{"scope","global"}}));
  const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(8);
  bool requested=false;
  while(std::chrono::steady_clock::now()<until) {
    render(); const auto item=state.snapshot().get("instances")->asArray().front();
    if(!requested && item.getString("preparation")!="waiting-clock") { ASSERT_TRUE(command("graphics-instance-trigger",{{"action","show"}})); requested=true; }
    if(item.getNumber("firstDrawSubmittedFrame")>0 && now>=1000) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  const auto first=state.snapshot().get("instances")->asArray().front(); ASSERT_GT(first.getNumber("firstDrawSubmittedFrame"),0.);
  const auto initialTime=first.get("programFields")->getString("time");
  const auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(1600); bool changed=false; int measured=0;
  while(std::chrono::steady_clock::now()<end) {
    const auto pixels=render(); ASSERT_EQ(baseline.size(),pixels.size()); EXPECT_NE(baseline,pixels);
    const auto item=state.snapshot().get("instances")->asArray().front();
    EXPECT_TRUE(item.get("currentlyComposed")->asBool()); EXPECT_EQ(1,item.getNumber("revision")); EXPECT_EQ(1,item.getNumber("programRevision"));
    changed=changed || item.get("programFields")->getString("time")!=initialTime; ++measured;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(changed); EXPECT_GT(measured,20);
}

TEST(GraphicsCompositionPixel, VerifiedPackageImagePreservesAlphaAndAcceptedBytesAfterFileChanges) {
  using corevideo::rpc::Json;
  std::string error;
  const auto asset = corevideo::graphics::graphicsAssetFromBytes("logo", graphicsTest::png(), error); ASSERT_TRUE(asset);
  graphicsTest::Package package(asset); const auto rootBytes = package.root.u8string(); const std::string root(rootBytes.begin(),rootBytes.end());
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  auto compositor = createGraphicsTestCompositor(); ASSERT_TRUE(compositor);
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "image-request-" + std::to_string(++sequence);
    payload["clientId"] = "image-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = "logo";
    return graphics.apply(Json::Object{{"type",type},{"graphics",std::move(payload)}});
  };
  const auto render = [&] {
    corevideo::modules::CompositorRenderPlan plan; plan.width = 320; plan.height = 180;
    corevideo::modules::CompositorRenderPlanLayer background; background.kind = "background"; background.hasFillColor = true; background.fillColor = "#0000FF";
    plan.layers.push_back(background); graphics.append(plan,false);
    auto frame = compositor->render(plan,{}); graphics.observe(frame); return frame.preview.bgra;
  };
  ASSERT_TRUE(command("graphics-template-install", {{"manifest",graphicsTest::imageDocument(asset).stringify()},{"packageRoot",root}}));
  const auto importLimit = std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while (graphics.snapshot().get("templates")->asArray().size() != 10 && std::chrono::steady_clock::now()<importLimit) { render(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
  ASSERT_EQ(10u,graphics.snapshot().get("templates")->asArray().size());
  ASSERT_TRUE(command("graphics-instance-create", {{"templateId","packaged-logo"},{"templateVersion",1},{"scope","global"}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"expectedRevision",1},{"action","show"}}));
  const auto limit = std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while (graphics.snapshot().get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame") == 0 && std::chrono::steady_clock::now()<limit) { render(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
  ASSERT_GT(graphics.snapshot().get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame"),0.);
  const auto pixels = render(); ASSERT_EQ(size_t(320*180*4),pixels.size());
  const auto left = (154*320+23)*4, right = (154*320+68)*4;
  EXPECT_GT(unsigned(pixels[left+2]),240u); EXPECT_LT(unsigned(pixels[left]),20u);
  EXPECT_LT(unsigned(pixels[right+2]),20u); EXPECT_NEAR(128.,double(pixels[right+1]),8.); EXPECT_NEAR(127.,double(pixels[right]),8.);
  { std::ofstream changed(package.file,std::ios::binary|std::ios::trunc); changed << "invalid replacement"; }
  EXPECT_EQ(pixels,render());
  EXPECT_GT(graphics.snapshot().getNumber("encodedTemplateAssetBytes"),0.);
}

TEST(GraphicsCompositionPixel, FullyTransparentPngRevealsBackgroundAndKeepsPartialAlpha) {
  using corevideo::rpc::Json;
  std::string error;
  const auto asset = corevideo::graphics::graphicsAssetFromBytes("logo", graphicsTest::png(0), error); ASSERT_TRUE(asset);
  graphicsTest::Package package(asset); const auto rootBytes = package.root.u8string(); const std::string root(rootBytes.begin(),rootBytes.end());
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  auto compositor = createGraphicsTestCompositor(); ASSERT_TRUE(compositor);
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "image-request-" + std::to_string(++sequence);
    payload["clientId"] = "image-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = "logo";
    return graphics.apply(Json::Object{{"type",type},{"graphics",std::move(payload)}});
  };
  const auto render = [&] {
    corevideo::modules::CompositorRenderPlan plan; plan.width = 320; plan.height = 180;
    corevideo::modules::CompositorRenderPlanLayer background; background.kind = "background"; background.hasFillColor = true; background.fillColor = "#0000FF";
    plan.layers.push_back(background); graphics.append(plan,false);
    auto frame = compositor->render(plan,{}); graphics.observe(frame); return frame.preview.bgra;
  };
  ASSERT_TRUE(command("graphics-template-install", {{"manifest",graphicsTest::imageDocument(asset).stringify()},{"packageRoot",root}}));
  const auto importLimit = std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while (graphics.snapshot().get("templates")->asArray().size() != 10 && std::chrono::steady_clock::now()<importLimit) { render(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
  ASSERT_EQ(10u,graphics.snapshot().get("templates")->asArray().size());
  ASSERT_TRUE(command("graphics-instance-create", {{"templateId","packaged-logo"},{"templateVersion",1},{"scope","global"}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"expectedRevision",1},{"action","show"}}));
  const auto limit = std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while (graphics.snapshot().get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame") == 0 && std::chrono::steady_clock::now()<limit) { render(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
  ASSERT_GT(graphics.snapshot().get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame"),0.);
  const auto pixels = render(); ASSERT_EQ(size_t(320*180*4),pixels.size());
  const auto left = (154*320+23)*4, right = (154*320+68)*4;
  EXPECT_LT(unsigned(pixels[left+2]),5u); EXPECT_GT(unsigned(pixels[left]),250u); EXPECT_LT(unsigned(pixels[left+1]),5u);
  EXPECT_LT(unsigned(pixels[right+2]),20u); EXPECT_NEAR(128.,double(pixels[right+1]),8.); EXPECT_NEAR(127.,double(pixels[right]),8.);
  { std::ofstream changed(package.file,std::ios::binary|std::ios::trunc); changed << "invalid replacement"; }
  EXPECT_EQ(pixels,render());
  EXPECT_GT(graphics.snapshot().getNumber("encodedTemplateAssetBytes"),0.);
}

TEST(GraphicsCompositionPixel, UploadedDeclarativeLogoPreservesAlphaAspectAndAcceptedProgram) {
  using corevideo::rpc::Json;
  std::string error;
  const auto asset = corevideo::graphics::graphicsAssetFromBytes("logo", graphicsTest::png(0), error); ASSERT_TRUE(asset);
  graphicsTest::Package package(asset); const auto rootBytes = package.root.u8string(); const std::string root(rootBytes.begin(),rootBytes.end());
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  auto compositor = createGraphicsTestCompositor(); ASSERT_TRUE(compositor);
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "image-request-" + std::to_string(++sequence);
    payload["clientId"] = "image-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = "logo";
    return graphics.apply(Json::Object{{"type",type},{"graphics",std::move(payload)}});
  };
  const auto render = [&] {
    corevideo::modules::CompositorRenderPlan plan; plan.width = 320; plan.height = 180;
    corevideo::modules::CompositorRenderPlanLayer background; background.kind = "background"; background.hasFillColor = true; background.fillColor = "#0000FF";
    plan.layers.push_back(background); graphics.append(plan,false);
    auto frame = compositor->render(plan,{}); graphics.observe(frame); return frame.preview.bgra;
  };
  ASSERT_TRUE(command("graphics-template-install", {{"manifest",graphicsTest::imageDocument(asset).stringify()},{"packageRoot",root}}));
  const auto importLimit = std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while (graphics.snapshot().get("templates")->asArray().size() != 10 && std::chrono::steady_clock::now()<importLimit) { render(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
  ASSERT_EQ(10u,graphics.snapshot().get("templates")->asArray().size());
  ASSERT_TRUE(command("graphics-instance-create", {{"templateId","corner-logo"},{"templateVersion",1},{"scope","global"},{"animations",Json::Object{{"in",Json::Object{{"type","none"}}},{"out",Json::Object{{"type","none"}}}}},{"image",Json::Object{{"templateId","packaged-logo"},{"templateVersion",1},{"assetId","logo"}}}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"expectedRevision",1},{"action","show"}}));
  const auto limit = std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while (graphics.snapshot().get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame") == 0 && std::chrono::steady_clock::now()<limit) { render(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
  ASSERT_GT(graphics.snapshot().get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame"),0.);
  const auto pixels = render(); ASSERT_EQ(size_t(320*180*4),pixels.size());
  const auto left = (24*320+286)*4, right = (24*320+300)*4;
  EXPECT_LT(unsigned(pixels[left+2]),5u); EXPECT_GT(unsigned(pixels[left]),250u); EXPECT_LT(unsigned(pixels[left+1]),5u);
  EXPECT_LT(unsigned(pixels[right+2]),20u); EXPECT_NEAR(128.,double(pixels[right+1]),8.); EXPECT_NEAR(127.,double(pixels[right]),8.);
  const auto letterbox = (12*320+300)*4;
  EXPECT_GT(unsigned(pixels[letterbox]),250u); EXPECT_LT(unsigned(pixels[letterbox+1]),5u);
  ASSERT_TRUE(command("graphics-instance-update", {{"expectedRevision",1},{"target","cue"},{"image",Json{}}}));
  EXPECT_EQ(pixels,render()); // private replacement cannot mutate accepted Program
  ASSERT_TRUE(command("graphics-instance-cue", {{"expectedRevision",2}}));
  const auto cueLimit=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while(graphics.snapshot().get("instances")->asArray().front().getNumber("cueRevision")!=2 && std::chrono::steady_clock::now()<cueLimit) {render();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
  ASSERT_EQ(graphics.snapshot().get("instances")->asArray().front().getNumber("cueRevision"),2.);
  ASSERT_TRUE(command("graphics-instance-trigger", {{"expectedRevision",2},{"action","show"}}));
  const auto changedLimit=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while(render()==pixels && std::chrono::steady_clock::now()<changedLimit) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  EXPECT_NE(pixels,render());
  const auto accepted=render();
  { std::ofstream changed(package.file,std::ios::binary|std::ios::trunc); changed << "invalid replacement"; }
  EXPECT_EQ(accepted,render());
  EXPECT_GT(graphics.snapshot().getNumber("encodedTemplateAssetBytes"),0.);
}

TEST(GraphicsRpcPixel, CommandsReachCoreStateAndActualProgramPixels) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = createGraphicsTestCompositor();
  ASSERT_NE(modules.compositor, nullptr);
  corevideo::core::MediaCore core(std::move(modules));
  corevideo::rpc::JsonRpcServer server(core);
  using corevideo::rpc::Json;
  int sequence = 0;
  const auto state = [&] {
    auto response = server.handle(Json::Object{{"id", "tick"}, {"type", "media-core-sync"}, {"commands", Json::Array{}}});
    EXPECT_TRUE(response.get("ok") && response.get("ok")->asBool());
    ASSERT_NE(response.get("snapshot"), nullptr);
    return *response.get("snapshot");
  };
  const auto initial = state();
  const auto epoch = initial.get("graphics")->getString("coreEpoch");
  ASSERT_FALSE(epoch.empty());
  const auto command = [&](const std::string& type, Json::Object payload) {
    const auto operation = "operation-" + std::to_string(++sequence);
    payload["schemaVersion"] = 1; payload["requestId"] = operation;
    payload["clientId"] = "rpc-qa"; payload["coreEpoch"] = epoch; payload["instanceId"] = "featured";
    auto response = server.handle(Json::Object{{"id", operation}, {"type", type}, {"graphics", std::move(payload)}});
    EXPECT_TRUE(response.get("ok") && response.get("ok")->asBool());
    const auto* snapshot = response.get("snapshot");
    ASSERT_NE(snapshot, nullptr);
    const auto* result = snapshot->get("graphics")->get("lastResult");
    EXPECT_EQ(operation, result->getString("requestId"));
    EXPECT_TRUE(result->get("accepted")->asBool()) << result->getString("reason");
    return *snapshot;
  };
  command("graphics-instance-create", {{"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"},
      {"fields", Json::Object{{"name", "Native RPC guest"}, {"title", "Engineer"}}}});
  command("graphics-instance-cue", {{"expectedRevision", 1}});
  command("graphics-instance-trigger", {{"expectedRevision", 1}, {"action", "show"}});
  Json onAir;
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < limit) {
    onAir = state();
    if (onAir.get("graphics")->get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame") > 0) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  const auto& instance = onAir.get("graphics")->get("instances")->asArray().front();
  EXPECT_GT(instance.getNumber("firstDrawSubmittedFrame"), 0.);
  ASSERT_NE(instance.get("preparationObservation"), nullptr);
  ASSERT_NE(instance.get("firstCompositionObservation"), nullptr);
  EXPECT_TRUE(corevideo::contracts::validateGraphicsPreparationFact(*instance.get("preparationObservation")));
  EXPECT_TRUE(corevideo::contracts::validateGraphicsCompositionFact(*instance.get("firstCompositionObservation")));
  ASSERT_NE(onAir.get("previewScene"), nullptr);
  EXPECT_TRUE(onAir.get("previewScene")->get("composite")->asBool());
  EXPECT_EQ(onAir.get("previewScene")->getNumber("layerCount"), 1.);
  ASSERT_NE(onAir.get("programFramePreview"), nullptr);
  const auto pixels = onAir.get("programFramePreview")->getString("bgraBase64");
  ASSERT_FALSE(pixels.empty());
  const auto cleared = command("graphics-program-clear", {{"channel", "all"}});
  EXPECT_EQ("hidden", cleared.get("graphics")->get("instances")->asArray().front().getString("visibility"));
  ASSERT_NE(cleared.get("programFramePreview"), nullptr);
  EXPECT_NE(pixels, cleared.get("programFramePreview")->getString("bgraBase64"));

  command("graphics-instance-remove", {{"expectedRevision", 1}});
  auto importedManifest = corevideo::graphics::GraphicsTemplate::corporateLowerThird()->document().asObject();
  importedManifest["templateId"] = "rpc-imported-lower-third"; importedManifest["templateVersion"] = 2;
  command("graphics-template-install", {{"manifest", Json(importedManifest).stringify()}});
  Json installed;
  const auto importLimit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  do {
    installed = state();
    const auto& imports = installed.get("graphics")->get("templateInstalls")->asArray();
    if (!imports.empty() && imports.back().getString("state") == "installed") break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  } while (std::chrono::steady_clock::now() < importLimit);
  ASSERT_EQ(10u, installed.get("graphics")->get("templates")->asArray().size());
  const auto generic = command("graphics-instance-create", {{"templateId", "rpc-imported-lower-third"}, {"templateVersion", 2}, {"scope", "global"},
      {"fields", Json::Object{{"name", "Corporate native — 日本語"}, {"title", ""}}},
      {"animations", Json::Object{{"in", Json::Object{{"type", "none"}}}, {"out", Json::Object{{"type", "none"}}}}}});
  EXPECT_EQ(10u, generic.get("graphics")->get("templates")->asArray().size());
  EXPECT_EQ(2., generic.get("graphics")->get("instances")->asArray().front().getNumber("templateVersion"));
  command("graphics-instance-cue", {{"expectedRevision", 2}});
  const auto cueLimit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  Json cued;
  while (std::chrono::steady_clock::now() < cueLimit) {
    cued = state();
    if (cued.get("graphics")->get("instances")->asArray().front().getNumber("cueRevision") == 2) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ(2., cued.get("graphics")->get("instances")->asArray().front().getNumber("cueRevision"));
  auto shown = command("graphics-instance-trigger", {{"expectedRevision", 2}, {"target", "cue"}, {"action", "show"}});
  const auto drawLimit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (shown.get("graphics")->get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame") == 0 &&
      std::chrono::steady_clock::now() < drawLimit) shown = state();
  const auto& genericRow = shown.get("graphics")->get("instances")->asArray().front();
  EXPECT_GT(genericRow.getNumber("firstDrawSubmittedFrame"), 0.);
  EXPECT_EQ("Corporate native — 日本語", genericRow.get("programFields")->getString("name"));
  EXPECT_EQ("", genericRow.get("programFields")->getString("title"));
  EXPECT_NE(cleared.get("programFramePreview")->getString("bgraBase64"), shown.get("programFramePreview")->getString("bgraBase64"));
  const auto firstGenericPixels = shown.get("programFramePreview")->getString("bgraBase64");
  auto glyphChange = command("graphics-instance-update", {{"expectedRevision", 2}, {"target", "program"},
      {"fields", Json::Object{{"name", "Different glyphs — العربية"}}}});
  const auto glyphLimit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while ((glyphChange.get("graphics")->get("instances")->asArray().front().getNumber("programRevision") != 3 ||
      glyphChange.get("graphics")->get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame") == 0) &&
      std::chrono::steady_clock::now() < glyphLimit) {
    glyphChange = state(); std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ(3., glyphChange.get("graphics")->get("instances")->asArray().front().getNumber("programRevision"));
  EXPECT_NE(firstGenericPixels, glyphChange.get("programFramePreview")->getString("bgraBase64")); // text, not just a plate
  const auto validGlyphPixels = glyphChange.get("programFramePreview")->getString("bgraBase64");
  auto fontFailure = command("graphics-instance-update", {{"expectedRevision", 3}, {"target", "program"},
      {"style", Json::Object{{"fontFamily", "Missing Corporate Font 9c2a8f77"}}}});
  const auto fontLimit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (fontFailure.get("graphics")->get("instances")->asArray().front().getString("preparation") != "failed" &&
      std::chrono::steady_clock::now() < fontLimit) {
    fontFailure = state(); std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_EQ("failed", fontFailure.get("graphics")->get("instances")->asArray().front().getString("preparation"));
  EXPECT_EQ(3., fontFailure.get("graphics")->get("instances")->asArray().front().getNumber("programRevision"));
  EXPECT_EQ(validGlyphPixels, fontFailure.get("programFramePreview")->getString("bgraBase64"));
}

TEST(GraphicsCompositionPixel, NativeFadeAndReversalReachActualGpuPixels) {
  auto compositor = createGraphicsTestCompositor();
  ASSERT_NE(compositor, nullptr);
  using corevideo::rpc::Json;
  double now = 0;
  corevideo::graphics::GraphicsInstances graphics{"test-core", [&] { return now; }};
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "operation-" + std::to_string(++sequence);
    payload["clientId"] = "timeline-gpu-qa"; payload["coreEpoch"] = "test-core";
    payload["instanceId"] = "featured"; payload["expectedRevision"] = 1;
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto render = [&] {
    corevideo::modules::CompositorRenderPlan plan;
    plan.width = 320; plan.height = 180;
    graphics.append(plan, false);
    auto frame = compositor->render(plan, {});
    graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto blank = render();
  ASSERT_FALSE(blank.empty());
  ASSERT_TRUE(command("graphics-instance-create", {{"templateId", "compact-solid"}, {"templateVersion", 1},
      {"scope", "global"}, {"fields", Json::Object{{"name", "Native animation"}}},
      {"animations", Json::Object{
          {"in", Json::Object{{"type", "fade"}, {"durationMs", 1000}}},
          {"out", Json::Object{{"type", "fade"}, {"durationMs", 1000}}}}}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"action", "show"}}));
  const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (row().getString("preparation") != "ready" && std::chrono::steady_clock::now() < limit) {
    render(); std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_EQ("ready", row().getString("preparation"));
  EXPECT_EQ(blank, render()); // zero-opacity native entrance
  now = 500;
  const auto half = render();
  EXPECT_NE(blank, half);
  now = 1000;
  const auto full = render();
  EXPECT_NE(half, full);
  ASSERT_TRUE(command("graphics-instance-trigger", {{"action", "hide"}}));
  EXPECT_EQ(full, render());
  now = 1500;
  EXPECT_EQ(half, render());
  ASSERT_TRUE(command("graphics-instance-trigger", {{"action", "show"}}));
  EXPECT_EQ(half, render()); // exact native pixels across the reversal boundary
  EXPECT_EQ(1., row().getNumber("revision"));
  ASSERT_TRUE(command("graphics-program-clear", {{"channel", "all"}}));
  EXPECT_EQ(blank, render());
}

TEST(GraphicsCompositionPixel, TextEffectsDrawShadowOutlineAndFill) {
  using namespace corevideo;
  auto compositor = createGraphicsTestCompositor();
  ASSERT_TRUE(compositor);
  auto input = std::make_shared<graphics::GraphicsTemplateInput>();
  std::string error;
  input->definition = graphics::GraphicsTemplate::load(R"({
    "schemaVersion":1,"templateId":"slice4-text","templateVersion":1,"name":"Text effects","family":"title",
    "canvas":{"width":1920,"height":1080},"bounds":{"width":320,"height":180},"brandTokens":[],"fields":[],
    "animations":{"in":{"type":"none"},"out":{"type":"none"}},
    "layers":[{"id":"text","type":"text","x":20,"y":15,"width":260,"height":130,
      "text":"Ada","font":"Segoe UI","fontSize":64,"color":"#FFFFFF",
      "outline":{"color":"#FF0000","width":3},"shadow":{"color":"#00FF00","x":12,"y":20,"blur":5}}]})", error);
  ASSERT_TRUE(input->definition) << error;
  input->fields = rpc::Json::Object{};
  input->brand = rpc::Json::Object{};
  modules::CompositorRenderPlan plan;
  plan.width = 320;
  plan.height = 180;
  modules::CompositorRenderPlanLayer layer;
  layer.layerId = "text-effects";
  layer.kind = "overlay";
  layer.rect = {0,0,1,1};
  layer.hasOverlayContent = true;
  layer.overlay.appearance.enabled = true;
  layer.overlay.graphicsTemplate = input;
  plan.layers.push_back(std::move(layer));
  int fill = 0, outline = 0, shadow = 0;
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (fill == 0 && std::chrono::steady_clock::now() < until) {
    const auto pixels = compositor->render(plan, {}).preview.bgra;
    for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
      const auto b = pixels[i], g = pixels[i+1], r = pixels[i+2];
      if (b > 220 && g > 220 && r > 220) ++fill;
      if (r > 180 && g < 50 && b < 50) ++outline;
      if (g > 180 && r < 50 && b < 50) ++shadow;
    }
    if (fill == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT_GT(fill, 100);
  EXPECT_GT(outline, 100);
  EXPECT_GT(shadow, 100);
}

TEST(GraphicsCompositionPixel, DataTablePublishesCompleteRowsAndKeepsAcceptedPixelsOnFailure) {
  using corevideo::rpc::Json;
  auto compositor = createGraphicsTestCompositor();
  ASSERT_TRUE(compositor);
  corevideo::graphics::GraphicsInstances graphics{"table-core"};
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object body) {
    body["schemaVersion"] = 1;
    body["requestId"] = "table-" + std::to_string(++sequence);
    body["clientId"] = "table-qa";
    body["coreEpoch"] = "table-core";
    body["instanceId"] = "scores";
    if (!body.count("expectedRevision")) body["expectedRevision"] = 1;
    return graphics.apply(Json::Object{{"type",type},{"graphics",std::move(body)}});
  };
  const auto render = [&] {
    corevideo::modules::CompositorRenderPlan plan; plan.width = 320; plan.height = 180;
    graphics.append(plan, false);
    auto frame = compositor->render(plan, {});
    graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto until = [&](const auto& predicate) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
      render();
      const auto snapshot = graphics.snapshot();
      if (predicate(snapshot)) return true;
      std::this_thread::yield();
    } while (std::chrono::steady_clock::now() < limit);
    return false;
  };
  const auto blank = render();
  ASSERT_TRUE(command("graphics-template-install", {{"manifest",R"({
    "schemaVersion":1,"templateId":"phase3-scoreboard","templateVersion":1,"name":"Scores","family":"title",
    "canvas":{"width":1920,"height":1080},"bounds":{"width":320,"height":180},"brandTokens":[],
    "fields":[{"id":"table-row-1","type":"string","default":"","maxLength":4096}],
    "animations":{"in":{"type":"none"},"out":{"type":"none"}},
    "layers":[{"id":"scores","type":"table","x":0,"y":0,"width":320,"height":180,
      "columns":[{"heading":"Player"},{"heading":"Score","align":"right"}],"rows":[{"field":"table-row-1"}],
      "rowHeight":56,"font":"Segoe UI","fontSize":28,"color":"#FFFFFF","headerFill":"#123456","rowFill":"#101010"}]
  })"}}));
  ASSERT_TRUE(until([](const Json& state) {
    const auto& installs = state.get("templateInstalls")->asArray();
    return !installs.empty() && installs.back().getString("state") == "installed";
  }));
  ASSERT_TRUE(command("graphics-instance-create", {{"templateId","phase3-scoreboard"},{"templateVersion",1},{"scope","global"},
      {"fields",Json::Object{{"table-row-1","[\"Ada\",\"10\"]"}}}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"action","show"}}));
  ASSERT_TRUE(until([](const Json& state) {
    return state.get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame") > 0;
  }));
  const auto first = render();
  EXPECT_NE(blank, first);
  ASSERT_TRUE(command("graphics-instance-update", {{"target","program"},
      {"fields",Json::Object{{"table-row-1","[\"Bob\",\"19\"]"}}}}));
  ASSERT_TRUE(until([](const Json& state) {
    return state.get("instances")->asArray().front().getNumber("programRevision") == 2;
  }));
  const auto second = render();
  EXPECT_NE(first, second);
  ASSERT_TRUE(command("graphics-instance-update", {{"target","program"},{"expectedRevision",2},
      {"fields",Json::Object{{"table-row-1","[19]"}}}}));
  ASSERT_TRUE(until([](const Json& state) {
    return state.get("instances")->asArray().front().getString("preparation") == "failed";
  }));
  const auto failed = graphics.snapshot();
  EXPECT_EQ(2., failed.get("instances")->asArray().front().getNumber("programRevision"));
  EXPECT_EQ(second, render());
}

TEST(GraphicsCompositionPixel, NewShapesDrawCoverageAndInsetStrokes) {
  using namespace corevideo;
  auto compositor = createGraphicsTestCompositor();
  ASSERT_TRUE(compositor);
  modules::CompositorRenderPlan plan;
  plan.width = 320;
  plan.height = 180;
  const auto blank = compositor->render(plan, {}).preview.bgra;
  ASSERT_EQ(320u * 180 * 4, blank.size());
  const auto input = std::make_shared<graphics::GraphicsTemplateInput>();
  std::string error;
  input->definition = graphics::GraphicsTemplate::load(R"({
    "schemaVersion":1,"templateId":"slice4-shapes","templateVersion":1,"name":"Shapes","family":"title",
    "canvas":{"width":1920,"height":1080},"bounds":{"width":320,"height":180},"brandTokens":[],"fields":[],"animations":{"in":{"type":"none"},"out":{"type":"none"}},
    "layers":[
      {"id":"oval","type":"ellipse","x":20,"y":20,"width":80,"height":60,"fill":"#FF0000","stroke":"#00FF00","strokeWidth":4},
      {"id":"rule","type":"line","x":120,"y":20,"width":60,"height":60,"diagonal":"up","stroke":"#FFFFFF","strokeWidth":4},
      {"id":"plate","type":"rect","x":200,"y":20,"width":60,"height":60,"cornerRadius":8,"fill":"#FF0000","stroke":"#00FF00","strokeWidth":4}
    ]})", error);
  ASSERT_TRUE(input->definition) << error;
  input->fields = rpc::Json::Object{};
  input->brand = rpc::Json::Object{};
  modules::CompositorRenderPlanLayer layer;
  layer.layerId = "shapes";
  layer.kind = "overlay";
  layer.rect = {0,0,1,1};
  layer.hasOverlayContent = true;
  layer.overlay.appearance.enabled = true;
  layer.overlay.graphicsTemplate = input;
  plan.layers.push_back(std::move(layer));
  auto pixels = blank;
  const auto ready = [&] { return pixels.size() == blank.size() && pixels[(320 * 50 + 60) * 4 + 2] > 200; };
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!ready() && std::chrono::steady_clock::now() < until) {
    pixels = compositor->render(plan, {}).preview.bgra;
    if (!ready()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_EQ(blank.size(), pixels.size());
  const auto channel = [](const auto& frame, int x, int y, int component) {
    return frame[(320 * y + x) * 4 + component];
  };
  EXPECT_GT(channel(pixels, 60, 50, 2), 200);
  EXPECT_GT(channel(pixels, 60, 22, 1), 200);
  EXPECT_EQ(channel(blank, 22, 22, 2), channel(pixels, 22, 22, 2));
  EXPECT_GT(channel(pixels, 150, 50, 2), 200);
  EXPECT_EQ(channel(blank, 125, 25, 2), channel(pixels, 125, 25, 2));
  EXPECT_GT(channel(pixels, 230, 22, 1), 200);
}

TEST(GraphicsCompositionPixel, BarLeadsTheWordsOnProgramPixels) {
  auto compositor = createGraphicsTestCompositor();
  ASSERT_NE(compositor, nullptr);
  using corevideo::rpc::Json;
  double now = 0;
  corevideo::graphics::GraphicsInstances graphics{"test-core", [&] { return now; }};
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1;
    payload["requestId"] = "motion-operation-" + std::to_string(++sequence);
    payload["clientId"] = "motion-gpu-qa";
    payload["coreEpoch"] = "test-core";
    payload["instanceId"] = "featured";
    payload.try_emplace("expectedRevision", 1);
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto render = [&](bool preview = false) {
    corevideo::modules::CompositorRenderPlan plan;
    plan.width = 320;
    plan.height = 180;
    graphics.append(plan, preview);
    auto frame = compositor->render(plan, {});
    graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto blank = render();
  ASSERT_EQ(320u * 180 * 4, blank.size());
  ASSERT_TRUE(command("graphics-template-install", {
      {"manifest",corevideo::graphics::test::motionFixture("bar-first.json")}}));
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  const auto installed = [&] {
    const auto* result = graphics.snapshot().get("templateInstalls");
    if (!result) return false;
    for (const auto& row : result->asArray()) if (row.getString("state") == "installed") return true;
    return false;
  };
  while (!installed() && std::chrono::steady_clock::now() < until) {
    render();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_TRUE(installed());
  ASSERT_TRUE(command("graphics-instance-create", {{"templateId","motion-bar-first"}, {"templateVersion",1},
      {"scope","global"}, {"style",Json::Object{{"backgroundColor","#203040"}}}, {"fields",Json::Object{{"name","Ada Lovelace"},{"title","Engineer"}}}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"action","show"}}));
  const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  const auto readyUntil = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (row().getString("visibility") != "entering" && std::chrono::steady_clock::now() < readyUntil) {
    render();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_EQ("entering", row().getString("visibility")) << row().stringify();
  const auto pixel = [](const auto& frame, int x, int y) {
    const auto begin = frame.begin() + (320 * y + x) * 4;
    return std::vector<uint8_t>(begin, begin + 4);
  };
  now = 100;
  const auto early = render();
  ASSERT_EQ(blank.size(), early.size());
  EXPECT_NE(pixel(blank, 33, 168), pixel(early, 33, 168));
  EXPECT_EQ(pixel(blank, 148, 168), pixel(early, 148, 168));
  now = 150;
  const auto beforeName = render();
  ASSERT_EQ(blank.size(), beforeName.size());
  const auto countNamePixels = [&](const auto& frame) {
    const auto plate = pixel(frame, 33, 168);
    int count = 0;
    for (int y = 149; y < 157; ++y) {
      for (int x = 24; x < 100; ++x) {
        if (pixel(frame, x, y) != plate) ++count;
      }
    }
    return count;
  };
  EXPECT_EQ(0, countNamePixels(beforeName));
  now = 600;
  const auto settled = render();
  ASSERT_EQ(blank.size(), settled.size());
  EXPECT_NE(pixel(blank, 148, 168), pixel(settled, 148, 168));
  EXPECT_GE(countNamePixels(settled), 20);
  EXPECT_EQ("on-air", row().getString("visibility"));
  ASSERT_TRUE(command("graphics-instance-cue", {{"rideTake",false}}));
  now = 700;
  const auto preview = render(true);
  EXPECT_EQ(settled, preview);
  now = 1200;
  EXPECT_EQ(preview, render(true));

  ASSERT_TRUE(command("graphics-program-clear", {{"channel","all"}}));
  ASSERT_TRUE(command("graphics-instance-update", {{"target","cue"}, {"animations",Json::Object{
      {"layers","whole"}, {"in",Json::Object{{"type","fade"},{"durationMs",1000},{"easing","linear"}}}}}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"action","show"},{"expectedRevision",2}}));
  const auto wholeReady = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (row().getString("visibility") != "entering" && std::chrono::steady_clock::now() < wholeReady) {
    render();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_EQ("entering", row().getString("visibility")) << row().getString("warning");
  now = 1700;
  const auto half = render();
  now = 2200;
  const auto full = render();
  ASSERT_EQ(blank.size(), half.size());
  ASSERT_EQ(blank.size(), full.size());
  const auto black = pixel(blank, 16, 160), blended = pixel(half, 16, 160), opaque = pixel(full, 16, 160);
  EXPECT_NE(black, opaque);
  for (size_t channel = 0; channel < 3; ++channel)
    EXPECT_NEAR((black[channel] + opaque[channel]) / 2., blended[channel], 2.);
}

#if !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS
TEST(GraphicsCompositionPixel, ThumbnailForALayeredTemplateMatchesItsSettledDesign) {
  using namespace corevideo;
  const auto manifest = graphics::test::motionFixture("bar-first.json");
  const auto parsed = rpc::Json::parse(manifest);
  ASSERT_TRUE(parsed);
  auto plain = parsed->asObject();
  auto layers = plain.at("layers").asArray();
  for (auto& node : layers) {
    auto layer = node.asObject();
    layer.erase("animations");
    node = std::move(layer);
  }
  plain["layers"] = std::move(layers);
  std::string error;
  const auto thumbnail = [&](const std::string& json) {
    auto input = std::make_shared<graphics::GraphicsTemplateInput>();
    input->definition = graphics::GraphicsTemplate::load(json, error);
    if (!input->definition) return std::vector<uint8_t>{};
    input->fields = input->definition->defaultFields();
    input->brand = graphics::test::motionBrand();
    modules::CompositorOverlayContent overlay;
    overlay.graphicsTemplate = std::move(input);
    return nativeThumbnail(overlay, 320, 51, error);
  };
  const auto layered = thumbnail(manifest);
  ASSERT_GT(layered.size(), 100u) << error;
  EXPECT_EQ(layered, thumbnail(rpc::Json(std::move(plain)).stringify())) << error;
}
#endif

TEST(GraphicsCompositionPixel, AutomaticIntroductionUsesActualSourceDrawAndClearPreventsReplay) {
  using corevideo::rpc::Json;
  auto compositor = createGraphicsTestCompositor();
  ASSERT_NE(compositor, nullptr);
  double now=0;corevideo::graphics::GraphicsInstances graphics{"test-core",[&]{return now;}};
  corevideo::modules::ZoomEngineParticipant participant;
  participant.id = 44; participant.sourceGeneration = 1; participant.displayName = "First guest"; participant.hasVideo = true;
  corevideo::modules::VideoFrame video;
  video.participantId = "44"; video.sourceGeneration = 1; video.sourceEpoch = 1; video.frameId = 1;
  video.width = video.pixelWidth = video.height = video.pixelHeight = 1; video.pixelStride = 4;
  video.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 30, 170, 255});
  graphics.observeSources({participant}, 7, {video});
  const auto binding = [&] { return *graphics.snapshot().get("sources")->asArray().front().get("identity"); };
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "operation-" + std::to_string(++sequence);
    payload["clientId"] = "binding-gpu-qa"; payload["coreEpoch"] = "test-core";
    payload["instanceId"] = "featured";
    if (!payload.count("expectedRevision")) payload["expectedRevision"] = 1;
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto basePlan = [&] {
    corevideo::modules::CompositorRenderPlan plan;
    plan.width = 320; plan.height = 180;
    corevideo::modules::CompositorRenderPlanLayer source;
    source.sourceId = "zoom:44"; source.participantId = "44"; source.kind = "participant-video";
    plan.layers.push_back(source);
    return plan;
  };
  const auto render = [&] {
    auto plan = basePlan(); graphics.append(plan, false, {video});
    auto frame = compositor->render(plan, {video}); graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto row=[&]() -> const Json& {return graphics.snapshot().get("instances")->asArray().front();};
  const auto clean=compositor->render(basePlan(),{video}).preview.bgra;
  ASSERT_TRUE(command("graphics-instance-create",{{"templateId","compact-solid"},{"templateVersion",1},{"scope","global"},{"fields",Json::Object{{"name","Private placeholder"}}}}));
  Json config=Json::Object{{"rules",Json::Array{Json::Object{{"id","intro"},{"instanceId","featured"},{"dwellMs",100},{"durationMs",0}}}}};
  ASSERT_TRUE(command("graphics-automation-configure",{{"configuration",config},{"expectedAutomationRevision",1}}));
  ASSERT_TRUE(command("graphics-automation-control",{{"action","set-mode"},{"mode","automatic"}}));
  ASSERT_TRUE(command("graphics-automation-control",{{"action","arm"},{"mode","automatic"},{"expectedAutomationRevision",2},{"expectedActivationRevision",graphics.snapshot().get("automation")->getNumber("activationRevision")}}));
  render();EXPECT_EQ(row().getNumber("programRevision"),0);now=101;render();
  const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while(row().getNumber("firstDrawSubmittedFrame")==0 && std::chrono::steady_clock::now()<until) {render();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
  ASSERT_GT(row().getNumber("firstDrawSubmittedFrame"),0);EXPECT_NE(clean,render());
  EXPECT_EQ(row().get("programFields")->getString("name"),"First guest");
  const auto& trace=graphics.snapshot().get("automation")->get("trace")->asArray();
  EXPECT_TRUE(std::any_of(trace.begin(),trace.end(),[](const auto& item){return item.getString("state")=="draw-submitted";}));
  ASSERT_TRUE(command("graphics-program-clear",{{"channel","all"}}));now=2000;
  EXPECT_EQ(clean,render());now=4000;EXPECT_EQ(clean,render());
  EXPECT_TRUE(graphics.snapshot().get("automation")->get("inhibited")->asBool());
}

TEST(GraphicsCompositionPixel, SourceGenerationReplacementCannotBurnThePreviousGuestIntoNewVideo) {
  using corevideo::rpc::Json;
  auto compositor = createGraphicsTestCompositor();
  ASSERT_NE(compositor, nullptr);
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  corevideo::modules::ZoomEngineParticipant participant;
  participant.id = 44; participant.sourceGeneration = 1; participant.displayName = "First guest"; participant.hasVideo = true;
  corevideo::modules::VideoFrame video;
  video.participantId = "44"; video.sourceGeneration = 1; video.sourceEpoch = 1; video.frameId = 1;
  video.width = video.pixelWidth = video.height = video.pixelHeight = 1; video.pixelStride = 4;
  video.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 30, 170, 255});
  graphics.observeSources({participant}, 7, {video});
  const auto binding = [&] { return *graphics.snapshot().get("sources")->asArray().front().get("identity"); };
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "operation-" + std::to_string(++sequence);
    payload["clientId"] = "binding-gpu-qa"; payload["coreEpoch"] = "test-core";
    payload["instanceId"] = "featured";
    if (!payload.count("expectedRevision")) payload["expectedRevision"] = 1;
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto basePlan = [&] {
    corevideo::modules::CompositorRenderPlan plan;
    plan.width = 320; plan.height = 180;
    corevideo::modules::CompositorRenderPlanLayer source;
    source.sourceId = "zoom:44"; source.participantId = "44"; source.kind = "participant-video";
    plan.layers.push_back(source);
    return plan;
  };
  const auto render = [&] {
    auto plan = basePlan(); graphics.append(plan, false, {video});
    auto frame = compositor->render(plan, {video}); graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  const auto pumpUntilDrawn = [&] {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (row().getNumber("firstDrawSubmittedFrame") == 0 && std::chrono::steady_clock::now() < limit) {
      render(); std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return row().getNumber("firstDrawSubmittedFrame") > 0;
  };
  ASSERT_TRUE(command("graphics-instance-create", {{"templateId", "compact-solid"}, {"templateVersion", 1},
      {"scope", "global"}, {"binding", binding()}, {"fields", Json::Object{{"name", "First guest"}, {"title", ""}}}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"action", "show"}}));
  ASSERT_TRUE(pumpUntilDrawn());
  const auto first = render(); ASSERT_FALSE(first.empty());
  auto qualifiedPlan = basePlan(); graphics.append(qualifiedPlan, false, {video});
  ASSERT_EQ(2u, qualifiedPlan.layers.size());
  auto metadataOnly = video; metadataOnly.pixels.reset();
  const auto slate = compositor->render(basePlan(), {metadataOnly}).preview.bgra;
  EXPECT_EQ(slate, compositor->render(qualifiedPlan, {metadataOnly}).preview.bgra);
  EXPECT_EQ(first, render()); // no source draw from a prior pass can qualify this pass
  video.sourceEpoch = UINT64_MAX; // format/texture epoch is not the subject identity
  graphics.observeSources({participant}, 7, {video});
  EXPECT_EQ(first, render());
  participant.sourceGeneration = 2; participant.displayName = "Second guest";
  video.sourceGeneration = 2; video.sourceEpoch = 9; video.frameId = 2;
  video.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{40, 170, 30, 255});
  graphics.observeSources({participant}, 7, {video});
  const auto cleanReplacement = compositor->render(basePlan(), {video}).preview.bgra;
  EXPECT_EQ(cleanReplacement, render()); // no old subject text over the replacement pixels
  EXPECT_EQ("hidden", row().getString("visibility"));
  EXPECT_FALSE(command("graphics-instance-trigger", {{"action", "show"}}));
  ASSERT_TRUE(command("graphics-instance-update", {{"target", "cue"}, {"binding", binding()},
      {"fields", Json::Object{{"name", "Second guest"}, {"title", ""}}}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", 2}}));
  ASSERT_TRUE(pumpUntilDrawn());
  EXPECT_NE(cleanReplacement, render());
  EXPECT_EQ("Second guest", row().get("programFields")->getString("name"));
  EXPECT_EQ("", row().get("programFields")->getString("title"));
}

TEST(GraphicsCompositionPixel, FailedFontPreparationRetainsAcceptedPixelsAndRepairsWithoutRestart) {
  using corevideo::rpc::Json;
  auto compositor = createGraphicsTestCompositor(); ASSERT_NE(compositor, nullptr);
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "operation-" + std::to_string(++sequence);
    payload["clientId"] = "font-gpu-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = "featured";
    if (!payload.count("expectedRevision")) payload["expectedRevision"] = 1;
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  const auto render = [&] {
    corevideo::modules::CompositorRenderPlan plan; plan.width = 320; plan.height = 180;
    graphics.append(plan, false);
    auto frame = compositor->render(plan, {}); graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto until = [&](const auto& predicate) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate() && std::chrono::steady_clock::now() < limit) {
      render(); std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return predicate();
  };
  ASSERT_TRUE(command("graphics-instance-create", {{"templateId", "compact-solid"}, {"templateVersion", 1},
      {"scope", "global"}, {"fields", Json::Object{{"name", "Accepted guest"}}}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"action", "show"}}));
  ASSERT_TRUE(until([&] { return row().getNumber("firstDrawSubmittedFrame") > 0; }));
  const auto accepted = render(); ASSERT_FALSE(accepted.empty());
  ASSERT_TRUE(command("graphics-instance-update", {{"target", "program"},
      {"style", Json::Object{{"fontFamily", "CoreVideo Missing Font 9c2a8f77"}}}}));
  ASSERT_TRUE(until([&] { return row().getString("preparation") == "failed"; }));
  EXPECT_EQ(1., row().getNumber("programRevision"));
  EXPECT_EQ(accepted, render());
  EXPECT_FALSE(row().get("showPending")->asBool());
  EXPECT_FALSE(command("graphics-instance-trigger", {{"action", "show"}, {"expectedRevision", 2}}));
  ASSERT_TRUE(command("graphics-instance-update", {{"target", "program"}, {"expectedRevision", 2},
      {"style", Json::Object{{"fontFamily", "Segoe UI"}}}, {"fields", Json::Object{{"name", "Repaired guest"}}}}));
  ASSERT_TRUE(until([&] { return row().getNumber("programRevision") == 3 && row().getNumber("firstDrawSubmittedFrame") > 0; }));
  EXPECT_NE(accepted, render());
  EXPECT_TRUE(row().get("programResource")->isObject());
}

TEST(GraphicsCompositionPixel, AcceptedRasterSurvivesDraftCachePressureAndANewRendererWithoutAnotherShow) {
  using corevideo::rpc::Json;
  auto compositor = createGraphicsTestCompositor(); ASSERT_NE(compositor, nullptr);
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "operation-" + std::to_string(++sequence);
    payload["clientId"] = "residency-gpu-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = "featured";
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  const auto render = [&](corevideo::modules::ICompositor& renderer) {
    corevideo::modules::CompositorRenderPlan plan; plan.width = 320; plan.height = 180;
    graphics.append(plan, false);
    auto frame = renderer.render(plan, {}); graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto until = [&](const auto& predicate, corevideo::modules::ICompositor& renderer) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate() && std::chrono::steady_clock::now() < limit) {
      render(renderer); std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return predicate();
  };
  ASSERT_TRUE(command("graphics-instance-create", {{"templateId", "compact-solid"}, {"templateVersion", 1},
      {"scope", "global"}, {"fields", Json::Object{{"name", "Accepted Program"}}}}));
  ASSERT_TRUE(command("graphics-instance-cue", {{"expectedRevision", 1}}));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"expectedRevision", 1}, {"action", "show"}}));
  ASSERT_TRUE(until([&] { return row().getNumber("firstDrawSubmittedFrame") > 0; }, *compositor));
  const auto accepted = render(*compositor); ASSERT_FALSE(accepted.empty());
  const auto acceptedKey = row().get("programResource")->getString("contentKey");
  ASSERT_EQ(64u, acceptedKey.size());
  // More sequential private revisions than the 16-entry cache; obsolete, unpinned drafts retire.
  constexpr int latestRevision = 80;
  for (int revision = 2; revision <= latestRevision; ++revision) {
    ASSERT_TRUE(command("graphics-instance-update", {{"expectedRevision", revision - 1}, {"target", "cue"},
        {"fields", Json::Object{{"name", "Private revision " + std::to_string(revision)}}}}));
    ASSERT_TRUE(until([&] { return row().getString("preparation") == "ready"; }, *compositor));
    EXPECT_EQ(accepted, render(*compositor));
    EXPECT_EQ(acceptedKey, row().get("programResource")->getString("contentKey"));
  }
  corevideo::modules::CompositorRenderPlan original; original.width = 320; original.height = 180;
  graphics.append(original, false);
  ASSERT_EQ(1u, original.layers.size());
  const auto oldDevice = original.layers.front().graphicsPreparedResource->deviceIdentity;
  auto replacement = createGraphicsTestCompositor(); ASSERT_NE(replacement, nullptr);
  bool restored = false;
  ASSERT_TRUE(until([&] { restored = render(*replacement) == accepted; return restored; }, *replacement));
  corevideo::modules::CompositorRenderPlan recovered; recovered.width = 320; recovered.height = 180;
  graphics.append(recovered, false);
  ASSERT_EQ(1u, recovered.layers.size());
#if COREVIDEO_WITH_D3D11
  // A new D3D11 compositor creates a new device: the resource is re-prepared.
  EXPECT_NE(oldDevice, recovered.layers.front().graphicsPreparedResource->deviceIdentity);
#else
  // Metal device identity is the GPU's registryID, stable for the process: a
  // second compositor on the same GPU shares the device and may adopt the
  // accepted texture directly. A different GPU (eGPU) would differ.
  EXPECT_EQ(oldDevice, recovered.layers.front().graphicsPreparedResource->deviceIdentity);
#endif
  EXPECT_EQ(1., row().getNumber("programRevision"));
  EXPECT_EQ(double(latestRevision), row().getNumber("revision"));
  EXPECT_EQ("Accepted Program", row().get("programFields")->getString("name"));
  EXPECT_EQ(acceptedKey, row().get("programResource")->getString("contentKey"));
  // This proves eventual pixel recovery only, not continuity during device replacement.
}

TEST(GraphicsCompositionPixel, AcceptedCuePixelsStaySeparateFromPrivateEditsAndProgramUntilExplicitShow) {
  using corevideo::rpc::Json;
  auto compositor = createGraphicsTestCompositor(); ASSERT_NE(compositor, nullptr);
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "operation-" + std::to_string(++sequence);
    payload["clientId"] = "cue-gpu-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = "featured";
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  const auto pixels = [&](bool cue) {
    corevideo::modules::CompositorRenderPlan plan; plan.width = 320; plan.height = 180;
    graphics.append(plan, cue);
    auto frame = compositor->render(plan, {});
    if (!cue) graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto untilReady = [&] {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (row().getString("preparation") != "ready" && std::chrono::steady_clock::now() < limit) {
      pixels(false); std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return row().getString("preparation") == "ready";
  };
  const auto blank = pixels(false); ASSERT_FALSE(blank.empty());
  ASSERT_TRUE(command("graphics-instance-create", {{"templateId", "compact-solid"}, {"templateVersion", 1},
      {"scope", "global"}, {"fields", Json::Object{{"name", "Accepted Cue"}, {"title", "Presenter"}}}}));
  ASSERT_TRUE(command("graphics-instance-cue", {{"expectedRevision", 1}})); ASSERT_TRUE(untilReady());
  const auto firstCue = pixels(true); EXPECT_NE(blank, firstCue); EXPECT_EQ(blank, pixels(false));
  ASSERT_TRUE(command("graphics-instance-update", {{"expectedRevision", 1}, {"target", "cue"},
      {"fields", Json::Object{{"name", "Private edit"}, {"title", ""}}}}));
  ASSERT_TRUE(untilReady());
  EXPECT_EQ(firstCue, pixels(true)); EXPECT_EQ(blank, pixels(false));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"expectedRevision", 1}, {"target", "cue"}, {"action", "show"}}));
  EXPECT_EQ(firstCue, pixels(false));
  ASSERT_TRUE(command("graphics-instance-cue", {{"expectedRevision", 2}}));
  const auto secondCue = pixels(true); EXPECT_NE(firstCue, secondCue); EXPECT_EQ(firstCue, pixels(false));
  ASSERT_TRUE(command("graphics-instance-trigger", {{"expectedRevision", 2}, {"target", "cue"}, {"action", "show"}}));
  EXPECT_EQ(secondCue, pixels(false));
}

TEST(GraphicsCompositionPixel, ThirtyTwoProgramAndCueInstancesRefuseExcessRevisionsWithoutLosingAcceptedPixels) {
  using corevideo::rpc::Json;
  auto compositor = createGraphicsTestCompositor(); ASSERT_NE(compositor, nullptr);
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  int operation = 0, revisionClock = 0;
  constexpr int kCount = int(corevideo::graphics::kMaxGraphicsInstances);  // 32 (P4)
  std::array<int, kCount> revisions{};
  const auto id = [](int index) { return "graphic-" + std::to_string(index + 1); };
  const auto command = [&](const std::string& type, int index, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "operation-" + std::to_string(++operation);
    payload["clientId"] = "thirty-two-instance-gpu-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = id(index);
    if (type != "graphics-instance-create") payload["expectedRevision"] = revisions[index];
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto rows = [&]() -> const Json::Array& { return graphics.snapshot().get("instances")->asArray(); };
  const auto render = [&](bool cue = false) {
    corevideo::modules::CompositorRenderPlan plan; plan.width = 320; plan.height = 180;
    graphics.append(plan, cue);
    auto frame = compositor->render(plan, {});
    if (!cue) graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto until = [&](const auto& predicate) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!predicate() && std::chrono::steady_clock::now() < limit) {
      render(); std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return predicate();
  };
  for (int index = 0; index < kCount; ++index) {
    ASSERT_TRUE(command("graphics-instance-create", index, {{"templateId", "compact-solid"}, {"templateVersion", 1},
        {"scope", "global"}, {"fields", Json::Object{{"name", "Program " + std::to_string(index + 1)}}}}));
    revisions[index] = ++revisionClock;
    ASSERT_TRUE(command("graphics-instance-trigger", index, {{"action", "show"}}));
  }
  ASSERT_TRUE(until([&] { return std::all_of(rows().begin(), rows().end(), [](const auto& row) {
    return row.getNumber("firstDrawSubmittedFrame") > 0;
  }); }));
  const auto program = render(); ASSERT_FALSE(program.empty());
  for (int index = 0; index < kCount; ++index) {
    ASSERT_TRUE(command("graphics-instance-update", index, {{"target", "cue"},
        {"fields", Json::Object{{"name", "Cue " + std::to_string(index + 1)}}}}));
    revisions[index] = ++revisionClock;
    ASSERT_TRUE(command("graphics-instance-cue", index, {}));
  }
  ASSERT_TRUE(until([&] { return std::all_of(rows().begin(), rows().end(), [](const auto& row) {
    return row.getNumber("cueRevision") == row.getNumber("revision");
  }); }));
  const auto cue = render(true); EXPECT_NE(program, cue);
  // Program + cue hold 64 distinct revision keys; one more private draft per
  // instance fills the 96 (kMaxRevisionKeys): 3 per instance, all accepted.
  for (int index = 0; index < kCount; ++index) {
    ASSERT_TRUE(command("graphics-instance-update", index, {{"target", "cue"},
        {"fields", Json::Object{{"name", "Draft " + std::to_string(index + 1)}}}})) << graphics.snapshot().get("lastResult")->stringify();
    revisions[index] = ++revisionClock;
  }
  // A pending cue keeps the old draft resident, so any further edit would be
  // the 97th key: refused, and nothing accepted is lost.
  for (int index = 0; index < kCount; ++index) {
    ASSERT_TRUE(command("graphics-instance-cue", index, {}));
    EXPECT_FALSE(command("graphics-instance-update", index, {{"target", "cue"},{"fields",Json::Object{{"name","Private excess"}}}}));
    EXPECT_EQ(graphics.snapshot().get("lastResult")->getString("reason"),"graphics-resident-revision-capacity");
  }
  ASSERT_EQ(size_t(kCount),rows().size());
  for(size_t index=0;index<rows().size();++index) {
    const auto& row=rows()[index];EXPECT_EQ(double(index+1),row.getNumber("programRevision"));
    EXPECT_EQ(double(index+1+2*kCount),row.getNumber("revision"));EXPECT_TRUE(row.get("programResource")->isObject());
  }
  EXPECT_EQ(program, render());
  ASSERT_TRUE(until([&] { return std::all_of(rows().begin(), rows().end(), [](const auto& row) {
    return row.getNumber("cueRevision") == row.getNumber("revision");
  }); })) << rows()[0].stringify() << " budget " << corevideo::graphics::GraphicsResourceBudget::process().counters().residentResources;
  const auto drafts = render(true); EXPECT_NE(cue, drafts); EXPECT_NE(program, drafts);
  for(const auto& row:rows()) EXPECT_TRUE(row.get("cueResource")->isObject());
  EXPECT_EQ(program, render()); EXPECT_EQ(drafts, render(true));
  const auto budget = corevideo::graphics::GraphicsResourceBudget::process().counters();
  EXPECT_LE(budget.gpuBytes, budget.gpuLimit); EXPECT_LE(budget.cpuHighWater, budget.cpuLimit);
  EXPECT_LE(budget.preparationHighWater, 2u);
  // Offscreen 320x180 composition/identity coverage, not full-output delivery acceptance.
}

#if COREVIDEO_WITH_D3D11
// P4 Task 1 review (Critical): one Program pass holds GPU read leases for every
// video image AND every graphics raster it draws. A 16-up wall of GPU video
// plus 17 graphics is 33 images; no layer may silently drop. The same frame
// composed with CPU video (no video leases) must be byte-identical, which
// proves every graphic drew, in the same order, over the same video.
TEST(GraphicsCompositionPixel, SixteenGpuVideoTilesAndSeventeenGraphicsAllDrawInOrder) {
  using corevideo::rpc::Json;
  using namespace corevideo::modules;
  const char* gpuRaw = std::getenv("COREVIDEO_GPU_CAPTURE"); const std::string gpuPrevious = gpuRaw ? gpuRaw : "";
  const char* monitorRaw = std::getenv("COREVIDEO_ISOLATE_MONITORS"); const std::string monitorPrevious = monitorRaw ? monitorRaw : "";
  _putenv_s("COREVIDEO_GPU_CAPTURE", "1"); _putenv_s("COREVIDEO_ISOLATE_MONITORS", "0");
  auto compositor = createD3D11Compositor();
  _putenv_s("COREVIDEO_GPU_CAPTURE", gpuPrevious.c_str()); _putenv_s("COREVIDEO_ISOLATE_MONITORS", monitorPrevious.c_str());
  ASSERT_NE(compositor, nullptr);
  ComPtrLite<ID3D11Device> producer; ComPtrLite<ID3D11DeviceContext> context;
  ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
      nullptr, 0, D3D11_SDK_VERSION, producer.put(), nullptr, context.put())));
  constexpr int kTiles = 16, kGraphics = 17, kSize = 64;
  // Sixteen sources, each its own colour, as GPU-only images and as CPU BGRA.
  std::vector<std::unique_ptr<D3DVideoFramePool>> pools;
  std::vector<VideoFrame> gpuFrames, cpuFrames;
  CompositorRenderPlan plan; plan.width = 320; plan.height = 180;
  for (int tile = 0; tile < kTiles; ++tile) {
    const auto id = "tile-" + std::to_string(tile);
    auto bytes = std::make_shared<std::vector<uint8_t>>(size_t(kSize) * kSize * 4);
    for (size_t i = 0; i < bytes->size(); i += 4) {
      (*bytes)[i] = uint8_t(20 + tile * 13); (*bytes)[i + 1] = uint8_t(200 - tile * 11); (*bytes)[i + 2] = uint8_t(60 + tile * 7); (*bytes)[i + 3] = 255;
    }
    pools.push_back(std::make_unique<D3DVideoFramePool>());
    ASSERT_TRUE(pools.back()->initialize(producer.get(), kSize, kSize, uint64_t(tile + 1)));
    const int slot = pools.back()->beginUpload(context.get(), bytes->data(), bytes->size(), kSize * 4);
    ASSERT_GE(slot, 0); context->Flush();
    VideoFrame frame;
    frame.participantId = id; frame.sourceEpoch = 1; frame.frameId = 1; frame.captureTimestamp100ns = 1000;
    frame.width = frame.naturalWidth = kSize; frame.height = frame.naturalHeight = kSize;
    const auto readyBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!(frame.gpuPixels = pools.back()->completed(context.get(), slot)) && std::chrono::steady_clock::now() < readyBy)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    ASSERT_NE(frame.gpuPixels, nullptr);
    gpuFrames.push_back(frame);
    VideoFrame cpu = frame; cpu.gpuPixels.reset(); cpu.frameId = 2;
    cpu.pixels = bytes; cpu.pixelWidth = cpu.pixelHeight = kSize; cpu.pixelStride = kSize * 4;
    cpuFrames.push_back(cpu);
    CompositorRenderPlanLayer layer;
    layer.kind = "participant-video"; layer.participantId = id; layer.sourceId = id; layer.layerId = "video:" + id;
    layer.rect = {float(tile % 4) / 4.f, float(tile / 4) / 4.f, .25f, .25f}; layer.borderStyle = "none";
    plan.layers.push_back(layer);
  }
  // Seventeen graphics on a staircase: each overlaps the next, so order shows.
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  int operation = 0;
  const auto command = [&](const std::string& type, int index, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "staircase-" + std::to_string(++operation);
    payload["clientId"] = "pass-lease-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = "g-" + std::to_string(index);
    payload["expectedRevision"] = index + 1;
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  for (int index = 0; index < kGraphics; ++index) {
    ASSERT_TRUE(command("graphics-instance-create", index, {{"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"},
        {"fields", Json::Object{{"name", "Graphic " + std::to_string(index + 1)}}},
        {"placement", Json::Object{{"anchor", "upper-left"}, {"x", 16 + index * 100}, {"y", 16 + index * 58}, {"scale", .5}}}}));
    ASSERT_TRUE(command("graphics-instance-trigger", index, {{"action", "show"}}));
  }
  const auto rows = [&]() -> const Json::Array& { return graphics.snapshot().get("instances")->asArray(); };
  std::vector<std::string> drawn;
  const auto render = [&](const std::vector<VideoFrame>& frames) {
    auto composed = plan; graphics.append(composed, false);
    auto frame = compositor->render(composed, frames);
    drawn.clear();
    for (const auto& fact : frame.graphicsFacts) if (fact.state == "draw-submitted") drawn.push_back(fact.instanceId);
    graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < limit && !std::all_of(rows().begin(), rows().end(), [](const auto& row) {
    return row.getNumber("firstDrawSubmittedFrame") > 0; })) {
    render(gpuFrames); std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  for (const auto& row : rows()) EXPECT_GT(row.getNumber("firstDrawSubmittedFrame"), 0) << row.getString("instanceId");
  const auto before = compositor->sourceTexStats();
  const auto gpu = render(gpuFrames);
  const auto after = compositor->sourceTexStats();
  ASSERT_FALSE(gpu.empty());
  EXPECT_EQ(size_t(kGraphics), drawn.size());
  EXPECT_EQ(after.cachedUploads, before.cachedUploads);    // all 16 videos came from GPU leases
  EXPECT_EQ(after.scratchUploads, before.scratchUploads);
  EXPECT_GE(after.cacheHits - before.cacheHits, uint64_t(kTiles));
  const auto cpu = render(cpuFrames);
  EXPECT_EQ(size_t(kGraphics), drawn.size());
  EXPECT_TRUE(gpu == cpu) << "GPU video + 17 graphics differs from CPU video + 17 graphics";
  // Every graphic contributes: hiding the top one changes Program.
  ASSERT_TRUE(command("graphics-instance-trigger", kGraphics - 1, {{"action", "hide"}}));
  std::vector<uint8_t> hidden;
  const auto hideBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  do { hidden = render(gpuFrames); } while (drawn.size() != size_t(kGraphics - 1) && std::chrono::steady_clock::now() < hideBy);
  for (int settle = 0; settle < 30; ++settle) hidden = render(gpuFrames);
  EXPECT_FALSE(hidden == gpu);
}
#endif

TEST(GraphicsCompositionPixel, CrawlUsesPreparedTextAndClipsBothDirections) {
  using namespace corevideo;
  auto compositor = createGraphicsTestCompositor();
  ASSERT_TRUE(compositor);
  modules::CompositorRenderPlan plan;
  plan.width = 320; plan.height = 180;
  const auto blank = compositor->render(plan, {}).preview.bgra;
  ASSERT_EQ(320u * 180 * 4, blank.size());
  for (const auto* direction : {"left", "right"}) {
    auto input = std::make_shared<graphics::GraphicsTemplateInput>();
    std::string error;
    const auto document = std::string(R"({
      "schemaVersion":1,"templateId":"pixel-crawl","templateVersion":1,"name":"Crawl","family":"title",
      "canvas":{"width":1920,"height":1080},"bounds":{"width":320,"height":180},"brandTokens":[],
      "fields":[{"id":"crawl-items","type":"string","default":"[\"MMMMMMMM\"]","maxLength":4096}],
      "animations":{"in":{"type":"none"},"out":{"type":"none"}},
      "layers":[{"id":"crop","type":"group","x":90,"y":65,"width":60,"height":50,"children":[
        {"id":"crawl","type":"crawl","x":0,"y":0,"width":80,"height":50,"font":"Segoe UI",
         "fontSize":32,"color":"#FFFFFF","items":{"field":"crawl-items"},"direction":")") + direction + R"("}]}]})";
    input->definition = graphics::GraphicsTemplate::load(document, error);
    ASSERT_TRUE(input->definition) << error;
    input->fields = input->definition->defaultFields();
    input->brand = rpc::Json::Object{};
    modules::CompositorRenderPlanLayer layer;
    layer.layerId = direction;
    layer.graphicsInstanceId = direction;
    layer.kind = "overlay";
    layer.rect = {0,0,1,1};
    layer.hasOverlayContent = true;
    layer.overlay.appearance.enabled = true;
    layer.overlay.graphicsTemplate = input;
    layer.overlay.graphicsCrawlDistance = 50.;
    plan.layers = {layer};
    auto pixels = blank;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
      pixels = compositor->render(plan, {}).preview.bgra;
      std::this_thread::yield();
    } while (pixels == blank && std::chrono::steady_clock::now() < until);
    ASSERT_EQ(blank.size(), pixels.size());
    ASSERT_NE(blank, pixels);
    for (size_t i = 0; i < pixels.size(); i += 4) {
      if (std::equal(pixels.begin() + i, pixels.begin() + i + 4, blank.begin() + i)) continue;
      const auto x = (i / 4) % 320, y = i / 4 / 320;
      ASSERT_TRUE(x >= 90 && x < 150 && y >= 65 && y < 115) << direction << " x=" << x << " y=" << y;
    }
    plan.layers.front().overlay.graphicsCrawlDistance = 0.;
    EXPECT_EQ(blank, compositor->render(plan, {}).preview.bgra);
  }
}

// Smart tile names (P4 Task 3): a plate is drawn inside its person's tile on
// real Program pixels. Full in a 4-up tile, compact in a 16-up tile, nothing
// in a tile below 90 px, and on an animating Tiles wall it rides the sampled
// tile at its prepared size. Only the plate's own pixels change.
TEST(GraphicsCompositionPixel, TilePlatesDrawFullCompactOrNothingInsideTheirTileAndRideTheWall) {
  using corevideo::rpc::Json;
  using namespace corevideo::modules;
  auto compositor = createGraphicsTestCompositor();
  ASSERT_NE(compositor, nullptr);
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  ZoomEngineParticipant participant;
  participant.id = 44; participant.sourceGeneration = 1; participant.displayName = "Ada"; participant.hasVideo = true;
  VideoFrame video;
  video.participantId = "44"; video.sourceGeneration = 1; video.sourceEpoch = 1; video.frameId = 1;
  video.width = video.pixelWidth = video.height = video.pixelHeight = 1; video.pixelStride = 4;
  video.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 30, 170, 255});
  graphics.observeSources({participant}, 7, {video});
  int sequence = 0;
  const auto command = [&](const std::string& type, const std::string& instanceId, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "tile-plate-" + std::to_string(++sequence);
    payload["clientId"] = "tile-plate-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = instanceId;
    if (!payload.count("expectedRevision")) payload["expectedRevision"] = 1;
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto plateTemplate = [](const std::string& id, const std::string& tileName, int width, int height, bool title) {
    std::string fields = R"([{"id":"name","type":"string","default":"Guest","required":true,"bindable":true,"maxLength":128})";
    if (title) fields += R"(,{"id":"title","type":"string","default":"","bindable":true,"maxLength":128})";
    fields += "]";
    const auto w = std::to_string(width), h = std::to_string(height);
    return R"({"schemaVersion":1,"templateId":")" + id + R"(","templateVersion":1,"name":")" + id +
        R"(","family":"lower-third","canvas":{"width":1920,"height":1080},"bounds":{"width":)" + w + R"(,"height":)" + h +
        R"(},"metadata":{"tileName":")" + tileName + R"("},"brandTokens":["brand.primary","brand.onPrimary","brand.fontBody"],"fields":)" + fields +
        R"(,"layers":[{"id":"plate","type":"rect","x":0,"y":0,"width":)" + w + R"(,"height":)" + h + R"(,"fill":{"token":"brand.primary"}},)" +
        R"({"id":"name-label","type":"text","text":{"field":"name"},"x":12,"y":4,"width":)" + std::to_string(width - 24) +
        R"(,"height":36,"font":{"token":"brand.fontBody"},"fontWeight":600,"fontSize":24,"lineHeight":1.2,"color":{"token":"brand.onPrimary"},"align":"left","maxLines":1,"overflow":"ellipsis"}],)" +
        R"("animations":{"in":{"type":"fade","durationMs":100,"easing":"ease-out"},"out":{"type":"fade","durationMs":100,"easing":"ease-in"}},"defaultPlacement":{"anchor":"lower-left","x":16,"y":-16,"scale":1}})";
  };
  const auto installed = [&](const std::string& id) {
    const auto& rows = graphics.snapshot().get("templates")->asArray();
    return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.getString("templateId") == id; });
  };
  for (const auto& [id, tileName, width, height, title] :
       {std::tuple{std::string("pixel-tile-full"), std::string("full"), 558, 84, true},
        std::tuple{std::string("pixel-tile-compact"), std::string("compact"), 396, 54, false}}) {
    ASSERT_TRUE(command("graphics-template-install", "installer", {{"manifest", plateTemplate(id, tileName, width, height, title)}}))
        << graphics.snapshot().get("lastResult")->stringify();
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!installed(id) && std::chrono::steady_clock::now() < limit) { graphics.observe({}); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    ASSERT_TRUE(installed(id)) << id;
  }
  // 320 x 180 (the readback size): the plates are sized to whole pixels at this
  // scale (558 x 84 -> 93 x 14, 396 x 54 -> 66 x 9), because the raster scales a
  // template by its rounded pixel height.
  constexpr int kWidth = 320, kHeight = 180;
  const auto layerFor = [](const std::string& layerId, const std::string& participantId, CompositorLayerRect rect) {
    CompositorRenderPlanLayer layer;
    layer.layerId = layerId; layer.kind = "participant-video"; layer.participantId = participantId;
    layer.sourceId = "zoom:" + participantId; layer.rect = rect; layer.borderStyle = "none";
    return layer;
  };
  const auto planOf = [&](std::vector<CompositorRenderPlanLayer> layers) {
    CompositorRenderPlan plan; plan.width = kWidth; plan.height = kHeight;
    CompositorRenderPlanLayer background;
    background.layerId = "background"; background.kind = "background"; background.hasFillColor = true; background.fillColor = "#101010";
    plan.layers.push_back(background);
    for (auto& layer : layers) plan.layers.push_back(std::move(layer));
    return plan;
  };
  // The 4-up the plate is shown on: Ada lower-right, three other people.
  const CompositorLayerRect fourUpTile{.5f, .5f, .5f, .5f};
  const auto fourUp = planOf({layerFor("route:45", "45", {0, 0, .5f, .5f}), layerFor("route:46", "46", {.5f, 0, .5f, .5f}),
      layerFor("route:47", "47", {0, .5f, .5f, .5f}), layerFor("route:44", "44", fourUpTile)});
  const auto render = [&](const CompositorRenderPlan& base, const std::function<void(CompositorRenderPlan&)>& after = {}) {
    auto plan = base; graphics.append(plan, false, {video});
    if (after) after(plan);
    auto frame = compositor->render(plan, {video}); graphics.observe(frame);
    return std::pair{frame.preview.bgra, plan};
  };
  const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  const auto binding = *graphics.snapshot().get("sources")->asArray().front().get("identity");
  ASSERT_TRUE(command("graphics-instance-create", "plate-a", {{"templateId", "pixel-tile-full"}, {"templateVersion", 1}, {"scope", "global"},
      {"slot", "tile-names"}, {"slotGroup", "tile-row"}, {"binding", binding},
      {"fields", Json::Object{{"name", "Ada"}, {"title", "Host"}}},
      {"tile", Json::Object{{"compactTemplateId", "pixel-tile-compact"}, {"compactTemplateVersion", 1}}}}))
      << graphics.snapshot().get("lastResult")->stringify();
  ASSERT_TRUE(command("graphics-instance-trigger", "plate-a", {{"action", "show"}}));
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (row().getNumber("firstDrawSubmittedFrame") == 0 && std::chrono::steady_clock::now() < limit) {
    render(fourUp); std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_GT(row().getNumber("firstDrawSubmittedFrame"), 0) << row().stringify();
  // Let the 100 ms entrance fade settle.
  const auto settleBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
  while (std::chrono::steady_clock::now() < settleBy) { render(fourUp); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
  // Program without any graphics, for comparison.
  const auto bare = [&](const CompositorRenderPlan& plan) { return compositor->render(plan, {video}).preview.bgra; };
  struct Box { int left = kWidth, top = kHeight, right = -1, bottom = -1, count = 0; };
  const auto changed = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    Box box;
    if (a.size() != b.size()) return box;
    for (int y = 0; y < kHeight; ++y) for (int x = 0; x < kWidth; ++x) {
      const size_t i = (size_t(y) * kWidth + x) * 4;
      if (std::abs(int(a[i]) - b[i]) + std::abs(int(a[i + 1]) - b[i + 1]) + std::abs(int(a[i + 2]) - b[i + 2]) <= 6) continue;
      box.left = std::min(box.left, x); box.right = std::max(box.right, x);
      box.top = std::min(box.top, y); box.bottom = std::max(box.bottom, y); ++box.count;
    }
    return box;
  };
  const double sx = kWidth / 1920.0, sy = kHeight / 1080.0;
  // Full: 558 x 84 at 16 px from the tile's left and bottom edges.
  {
    const auto [pixels, plan] = render(fourUp);
    ASSERT_EQ(size_t(kWidth) * kHeight * 4, pixels.size());
    const auto box = changed(pixels, bare(fourUp));
    ASSERT_GT(box.count, 0) << "the plate never reached Program";
    EXPECT_NEAR(box.left, fourUpTile.x * kWidth + 16 * sx, 1.5);
    EXPECT_NEAR(box.right + 1, fourUpTile.x * kWidth + (16 + 558) * sx, 1.5);
    EXPECT_NEAR(box.bottom + 1, kHeight - 16 * sy, 1.5);
    EXPECT_NEAR(box.top, kHeight - (16 + 84) * sy, 1.5);
  }
  // Compact: a 16-up tile (480 x 270 at the reference) carries the 396 x 54 copy.
  const CompositorLayerRect sixteenUpTile{.25f, .25f, .25f, .25f};
  const auto sixteenUp = planOf({layerFor("tile:45", "45", {0, 0, .25f, .25f}), layerFor("tile:44", "44", sixteenUpTile)});
  {
    const auto [pixels, plan] = render(sixteenUp);
    const auto box = changed(pixels, bare(sixteenUp));
    ASSERT_GT(box.count, 0) << "the compact plate never reached Program";
    EXPECT_NEAR(box.left, sixteenUpTile.x * kWidth + 16 * sx, 1.5);
    EXPECT_NEAR(box.right + 1, sixteenUpTile.x * kWidth + (16 + 396) * sx, 1.5);
    EXPECT_NEAR(box.bottom + 1, (sixteenUpTile.y + sixteenUpTile.height) * kHeight - 16 * sy, 1.5);
    EXPECT_NEAR(box.top, (sixteenUpTile.y + sixteenUpTile.height) * kHeight - (16 + 54) * sy, 1.5);
  }
  // None: Ada's tile is 89 px tall at the reference. Program is the bare scene, byte for byte.
  const auto tiny = planOf({layerFor("tile:45", "45", {0, 0, .5f, .5f}), layerFor("tile:46", "46", {.5f, 0, .5f, .5f}),
      layerFor("tile:44", "44", {0, .6f, 300.f / 1920.f, 89.f / 1080.f})});
  EXPECT_TRUE(render(tiny).first == bare(tiny)) << "a plate drew on a tile below 90 px";
  // A solo shot (solo names, 2026-11-30): Ada full frame gets the FULL plate in the frame's lower third, inside the 5 % action-safe
  // margin (96 x 54 px at the reference), not 16 px from the layer's corner.
  const auto oneUp = planOf({layerFor("route:44", "44", {0, 0, 1, 1})});
  {
    const auto [pixels, plan] = render(oneUp);
    const auto box = changed(pixels, bare(oneUp));
    ASSERT_GT(box.count, 0) << "the solo plate never reached Program";
    EXPECT_NEAR(box.left, 96 * sx, 1.5);
    EXPECT_NEAR(box.right + 1, (96 + 558) * sx, 1.5);
    EXPECT_NEAR(box.bottom + 1, kHeight - 54 * sy, 1.5);
    EXPECT_NEAR(box.top, kHeight - (54 + 84) * sy, 1.5);
  }
  // Ada as a small picture-in-picture over a full-frame share is not the main picture, and her 384 x 216 picture is too narrow
  // for the compact plate at its designed size (S13 names her inside it). Round 2 (owner defect 2026-12-02): the compact plate
  // shrinks to fit: (384 - 32) / 396 -> 227/256, its 24 px name at 21.3 px. Drawn once its own raster is ready, inside her picture.
  auto share = layerFor("route:share", "46", {0, 0, 1, 1}); share.kind = "screen-share";
  const auto pip = planOf({share, layerFor("route:44", "44", {.75f, .75f, .2f, .2f})});
  {
    Box box;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (box.count == 0 && std::chrono::steady_clock::now() < until) {
      box = changed(render(pip).first, bare(pip));
      if (box.count == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ASSERT_GT(box.count, 0) << "the shrunk compact plate never reached Program on the picture-in-picture";
    const double scaledW = 396.0 * 227.0 / 256.0;
    EXPECT_NEAR(box.left, .75 * kWidth + 16 * sx, 1.5);
    EXPECT_NEAR(box.right + 1, .75 * kWidth + (16 + scaledW) * sx, 1.5);
    EXPECT_NEAR(box.bottom + 1, .95 * kHeight - 16 * sy, 1.5);
  }
  // The animating wall: Ada's member moves from x 0.0 to 0.5. The plan carries
  // the target, append() places against it, and the wall animation moves the
  // plate with the sampled tile at its prepared size (MediaCore's order).
  corevideo::compositor::TilesPlanAnimation wall;
  const auto wallPlan = [&](float x) {
    return planOf({layerFor("tile:zoom:45", "45", {x < .25f ? .5f : 0.f, 0, .5f, .5f}), layerFor("tile:zoom:44", "44", {x, .5f, .5f, .5f})});
  };
  double nowMs = 0;
  for (int tick = 0; tick < 4; ++tick, nowMs += 1000) {
    auto settled = wallPlan(0.f);
    wall.advance(settled, "scene:wall", true, true, 400, nowMs);
  }
  nowMs -= 1000;  // the last settled tick
  {
    // Settled at x 0: the plate sits at 16 px in.
    const auto [pixels, plan] = render(wallPlan(0.f), [&](CompositorRenderPlan& p) { wall.applyLatest(p, "scene:wall"); });
    auto bareSettled = wallPlan(0.f); wall.applyLatest(bareSettled, "scene:wall");
    const auto box = changed(pixels, bare(bareSettled));
    ASSERT_GT(box.count, 0);
    EXPECT_NEAR(box.left, 16 * sx, 1.5);
  }
  const auto moving = wallPlan(.5f);
  CompositorRenderPlan sampledBare;
  const auto [pixels, plan] = render(moving, [&](CompositorRenderPlan& p) {
    nowMs += 120;
    wall.advance(p, "scene:wall", true, true, 400, nowMs);
    sampledBare = p;
    sampledBare.layers.erase(std::remove_if(sampledBare.layers.begin(), sampledBare.layers.end(),
        [](const auto& layer) { return layer.layerId.rfind("graphics:", 0) == 0; }), sampledBare.layers.end());
  });
  const auto tile = std::find_if(plan.layers.begin(), plan.layers.end(), [](const auto& layer) { return layer.layerId == "tile:zoom:44"; });
  const auto plate = std::find_if(plan.layers.begin(), plan.layers.end(), [](const auto& layer) { return layer.layerId == "graphics:plate-a"; });
  ASSERT_NE(tile, plan.layers.end()); ASSERT_NE(plate, plan.layers.end());
  ASSERT_GT(tile->rect.x, 0.01f); ASSERT_LT(tile->rect.x, .49f) << "sample the wall mid-flight";
  EXPECT_NEAR(plate->rect.width, 558.f / 1920.f, 1e-6);  // never resized (ruling 3)
  const auto box = changed(pixels, bare(sampledBare));
  ASSERT_GT(box.count, 0) << "the plate vanished while its tile moved";
  EXPECT_NEAR(box.left, tile->rect.x * kWidth + 16 * sx, 1.5);
  EXPECT_NEAR(box.right + 1, tile->rect.x * kWidth + (16 + 558) * sx, 1.5);
}

// Round 2 (owner defect 2026-12-02): the owner's CoreVideo Tiles 2 (8 people, 9:16, gutter 1.23 %, margin 4.32 %) on real
// Program pixels. The grid is two rows of four 273.8 x 486.7 px tiles; neither the full (560 x 84) nor the compact (400 x 52, a
// 32 px name, the minimal-line shape) plate fits a tile's width, so the compact plate is drawn shrunk to fit at 154/256: a
// 240.6 x 31.3 px plate at 16 px from the tile's left and bottom edges, in every one of the eight tiles.
TEST(GraphicsCompositionPixel, TheOwnersNarrowWallDrawsAShrunkPlateInEveryTile) {
  using corevideo::rpc::Json;
  using namespace corevideo::modules;
  auto compositor = createGraphicsTestCompositor();
  ASSERT_NE(compositor, nullptr);
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  ZoomEngineParticipant participant;
  participant.id = 44; participant.sourceGeneration = 1; participant.displayName = "Ada"; participant.hasVideo = true;
  VideoFrame video;
  video.participantId = "44"; video.sourceGeneration = 1; video.sourceEpoch = 1; video.frameId = 1;
  video.width = video.pixelWidth = video.height = video.pixelHeight = 1; video.pixelStride = 4;
  video.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 30, 170, 255});
  graphics.observeSources({participant}, 7, {video});
  int sequence = 0;
  const auto command = [&](const std::string& type, const std::string& instanceId, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "owner-wall-" + std::to_string(++sequence);
    payload["clientId"] = "tile-plate-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = instanceId;
    if (!payload.count("expectedRevision")) payload["expectedRevision"] = 1;
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto plateTemplate = [](const std::string& id, const std::string& tileName, int width, int height, int fontSize, bool title) {
    std::string fields = R"([{"id":"name","type":"string","default":"Guest","required":true,"bindable":true,"maxLength":128})";
    if (title) fields += R"(,{"id":"title","type":"string","default":"","bindable":true,"maxLength":128})";
    fields += "]";
    const auto w = std::to_string(width), h = std::to_string(height);
    return R"({"schemaVersion":1,"templateId":")" + id + R"(","templateVersion":1,"name":")" + id +
        R"(","family":"lower-third","canvas":{"width":1920,"height":1080},"bounds":{"width":)" + w + R"(,"height":)" + h +
        R"(},"metadata":{"tileName":")" + tileName + R"("},"brandTokens":["brand.primary","brand.onPrimary","brand.fontBody"],"fields":)" + fields +
        R"(,"layers":[{"id":"plate","type":"rect","x":0,"y":0,"width":)" + w + R"(,"height":)" + h + R"(,"fill":{"token":"brand.primary"}},)" +
        R"({"id":"name-label","type":"text","text":{"field":"name"},"x":12,"y":4,"width":)" + std::to_string(width - 24) +
        R"(,"height":44,"font":{"token":"brand.fontBody"},"fontWeight":600,"fontSize":)" + std::to_string(fontSize) +
        R"(,"lineHeight":1.2,"color":{"token":"brand.onPrimary"},"align":"left","maxLines":1,"overflow":"ellipsis"}],)" +
        R"("animations":{"in":{"type":"fade","durationMs":100,"easing":"ease-out"},"out":{"type":"fade","durationMs":100,"easing":"ease-in"}},"defaultPlacement":{"anchor":"lower-left","x":16,"y":-16,"scale":1}})";
  };
  const auto installed = [&](const std::string& id) {
    const auto& rows = graphics.snapshot().get("templates")->asArray();
    return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.getString("templateId") == id; });
  };
  for (const auto& [id, tileName, width, height, fontSize, title] :
       {std::tuple{std::string("owner-tile-full"), std::string("full"), 560, 84, 28, true},
        std::tuple{std::string("owner-tile-compact"), std::string("compact"), 400, 52, 32, false}}) {
    ASSERT_TRUE(command("graphics-template-install", "installer", {{"manifest", plateTemplate(id, tileName, width, height, fontSize, title)}}))
        << graphics.snapshot().get("lastResult")->stringify();
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!installed(id) && std::chrono::steady_clock::now() < limit) { graphics.observe({}); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    ASSERT_TRUE(installed(id)) << id;
  }
  constexpr int kWidth = 320, kHeight = 180;
  // The shell's Tiles grid (DynamicGalleryLayoutService.BuildRects) for the owner's wall.
  std::vector<CompositorLayerRect> wall;
  {
    const double canvas = 16.0 / 9.0, tileAspect = 9.0 / 16.0, gutterY = 0.0123, marginY = 0.0432;
    const double gutterX = gutterY / canvas, marginX = marginY / canvas;
    int bestColumns = 1, bestRows = 8; double bestW = 0, bestH = 0;
    for (int columns = 1; columns <= 8; ++columns) {
      const int rows = (8 + columns - 1) / columns;
      const double aw = 1 - 2 * marginX - (columns - 1) * gutterX, ah = 1 - 2 * marginY - (rows - 1) * gutterY;
      const double w = std::min(aw / columns, (ah / rows) * tileAspect / canvas), h = w * canvas / tileAspect;
      if (w * h > bestW * bestH + 1e-7) { bestColumns = columns; bestRows = rows; bestW = w; bestH = h; }
    }
    const double gridH = bestRows * bestH + (bestRows - 1) * gutterY, top = (1 - gridH) / 2;
    for (int row = 0; row < bestRows; ++row) {
      const int inRow = std::min(bestColumns, 8 - row * bestColumns);
      const double rowW = inRow * bestW + (inRow - 1) * gutterX, left = (1 - rowW) / 2;
      for (int column = 0; column < inRow; ++column)
        wall.push_back({float(left + column * (bestW + gutterX)), float(top + row * (bestH + gutterY)), float(bestW), float(bestH)});
    }
  }
  ASSERT_EQ(8u, wall.size());
  ASSERT_TRUE(std::abs(wall[0].width * 1920.0 - 273.77) < 0.05) << wall[0].width * 1920.0;
  const auto layerFor = [](const std::string& layerId, const std::string& participantId, CompositorLayerRect rect) {
    CompositorRenderPlanLayer layer;
    layer.layerId = layerId; layer.kind = "participant-video"; layer.participantId = participantId;
    layer.sourceId = "zoom:" + participantId; layer.rect = rect; layer.borderStyle = "none";
    return layer;
  };
  // Ada in tile `at`; seven other people in the rest (no plates for them here).
  const auto wallWithAdaAt = [&](size_t at) {
    CompositorRenderPlan plan; plan.width = kWidth; plan.height = kHeight;
    CompositorRenderPlanLayer background;
    background.layerId = "background"; background.kind = "background"; background.hasFillColor = true; background.fillColor = "#101010";
    plan.layers.push_back(background);
    int other = 45;
    for (size_t i = 0; i < wall.size(); ++i)
      plan.layers.push_back(i == at ? layerFor("tile:44", "44", wall[i]) : layerFor("tile:" + std::to_string(other), std::to_string(other++), wall[i]));
    return plan;
  };
  const auto render = [&](const CompositorRenderPlan& base) {
    auto plan = base; graphics.append(plan, false, {video});
    auto frame = compositor->render(plan, {video}); graphics.observe(frame); graphics.observeTiles(plan, nullptr);
    return frame.preview.bgra;
  };
  const auto bare = [&](const CompositorRenderPlan& plan) { return compositor->render(plan, {video}).preview.bgra; };
  const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  const auto binding = *graphics.snapshot().get("sources")->asArray().front().get("identity");
  ASSERT_TRUE(command("graphics-instance-create", "plate-a", {{"templateId", "owner-tile-full"}, {"templateVersion", 1}, {"scope", "global"},
      {"slot", "tile-names"}, {"slotGroup", "tile-row"}, {"binding", binding},
      {"fields", Json::Object{{"name", "Ada"}, {"title", "Host"}}},
      {"tile", Json::Object{{"compactTemplateId", "owner-tile-compact"}, {"compactTemplateVersion", 1}}}}))
      << graphics.snapshot().get("lastResult")->stringify();
  ASSERT_TRUE(command("graphics-instance-trigger", "plate-a", {{"action", "show"}}));
  struct Box { int left = kWidth, top = kHeight, right = -1, bottom = -1, count = 0; };
  const auto changed = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    Box box;
    if (a.size() != b.size()) return box;
    for (int y = 0; y < kHeight; ++y) for (int x = 0; x < kWidth; ++x) {
      const size_t i = (size_t(y) * kWidth + x) * 4;
      if (std::abs(int(a[i]) - b[i]) + std::abs(int(a[i + 1]) - b[i + 1]) + std::abs(int(a[i + 2]) - b[i + 2]) <= 6) continue;
      box.left = std::min(box.left, x); box.right = std::max(box.right, x);
      box.top = std::min(box.top, y); box.bottom = std::max(box.bottom, y); ++box.count;
    }
    return box;
  };
  const double sx = kWidth / 1920.0, sy = kHeight / 1080.0, scale = 154.0 / 256.0;
  for (size_t at = 0; at < wall.size(); ++at) {
    const auto plan = wallWithAdaAt(at);
    const auto& tile = wall[at];
    Box box;
    // Until the scaled raster is prepared (once) and the entrance has settled.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < until) {
      box = changed(render(plan), bare(plan));
      if (box.count > 0 && row().getNumber("firstDrawSubmittedFrame") > 0) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto settleBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (std::chrono::steady_clock::now() < settleBy) { render(plan); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    box = changed(render(plan), bare(plan));
    ASSERT_GT(box.count, 0) << "no plate pixels in tile " << at;
    EXPECT_EQ("compact-scaled", row().get("tile")->getString("variant")) << at;
    EXPECT_NEAR(scale, row().get("tile")->getNumber("scale"), 1e-9) << at;
    // At this 320 x 180 readback the raster is sized by its rounded pixel height (5 px for 31.3 reference px), and its width
    // follows the plate's aspect; at 1080 lines it is the exact 240.6 x 31.3.
    const double plateH = std::round(52 * scale * sy), plateW = plateH * 400.0 / 52.0;
    EXPECT_NEAR(box.left, tile.x * kWidth + 16 * sx, 1.5) << at << " left " << box.left;
    EXPECT_NEAR(box.right + 1, tile.x * kWidth + 16 * sx + plateW, 1.5) << at << " right " << box.right;
    EXPECT_NEAR(box.bottom + 1, (tile.y + tile.height) * kHeight - 16 * sy, 1.5) << at;
    EXPECT_NEAR(box.top, (tile.y + tile.height) * kHeight - 16 * sy - plateH, 1.5) << at;
  }
}

namespace {
// The shell's Tiles grid (DynamicGalleryLayoutService.BuildRects) for the owner's CoreVideo Tiles 2: 8 people, 9:16, gutter 1.23 %,
// margin 4.32 %: two rows of four 273.8 x 486.7 px tiles at the 1080 reference.
std::vector<corevideo::modules::CompositorLayerRect> ownersWallRects() {
  std::vector<corevideo::modules::CompositorLayerRect> wall;
  const double canvas = 16.0 / 9.0, tileAspect = 9.0 / 16.0, gutterY = 0.0123, marginY = 0.0432;
  const double gutterX = gutterY / canvas, marginX = marginY / canvas;
  int bestColumns = 1, bestRows = 8; double bestW = 0, bestH = 0;
  for (int columns = 1; columns <= 8; ++columns) {
    const int rows = (8 + columns - 1) / columns;
    const double aw = 1 - 2 * marginX - (columns - 1) * gutterX, ah = 1 - 2 * marginY - (rows - 1) * gutterY;
    const double w = std::min(aw / columns, (ah / rows) * tileAspect / canvas), h = w * canvas / tileAspect;
    if (w * h > bestW * bestH + 1e-7) { bestColumns = columns; bestRows = rows; bestW = w; bestH = h; }
  }
  const double gridH = bestRows * bestH + (bestRows - 1) * gutterY, top = (1 - gridH) / 2;
  for (int row = 0; row < bestRows; ++row) {
    const int inRow = std::min(bestColumns, 8 - row * bestColumns);
    const double rowW = inRow * bestW + (inRow - 1) * gutterX, left = (1 - rowW) / 2;
    for (int column = 0; column < inRow; ++column)
      wall.push_back({float(left + column * (bestW + gutterX)), float(top + row * (bestH + gutterY)), float(bestW), float(bestH)});
  }
  return wall;
}
}  // namespace

// Task 8.1 (owner ruling 2026-12-03): Tile names never draw as bare text. Every shipped pack's tile name plate, on the owner's
// wall geometry with the owner's show palette, draws a band behind the name: in the plate's box, the part to the right of a
// short name is the band, not the picture. A pack whose compact name would fall under the 16 px floor at this wall's scale
// (corporate-clarity, 26 px -> 15.6 px) draws nothing and says too-small; the floor is not loosened. Real D3D11 Program pixels
// at 1920 x 1080, so the 240 x 31 px plate is measured at its reference size. A compact plate narrow enough to fit the tile
// with its 16 px insets (Studio Hour's 240 px plate, Task 8.2) is drawn at its designed size, variant compact, scale 1.
TEST(GraphicsCompositionPixel, EveryPacksTileNameDrawsABandBehindTheNameOnTheOwnersWall) {
  using corevideo::rpc::Json;
  using namespace corevideo::modules;
  namespace fs = std::filesystem;
  auto compositor = createGraphicsTestCompositor();
  ASSERT_NE(compositor, nullptr);
  const fs::path packsDir = fs::path(std::string(COREVIDEO_REPO_ROOT)) / "native" / "resources" / "graphics-packs";
  // bandWidth: the width the band is judged over. A plate that hugs its name (a width "auto" rect, Talk Studio since version 3)
  // is only guaranteed its minWidth for a short name like "Ada"; a fixed plate, its full width.
  struct Pack { std::string id; double compactNamePx = 0, compactWidth = 0, compactHeight = 0, compactVersion = 1, bandWidth = 0; };
  std::vector<Pack> packs;
  for (const auto& entry : fs::directory_iterator(packsDir)) {
    const auto path = entry.path() / "templates" / "tile-name-compact.json";
    if (!fs::exists(path)) continue;
    std::ifstream in(path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto document = Json::parse(text);
    ASSERT_TRUE(document) << path.string();
    Pack pack;
    pack.id = entry.path().filename().string();
    pack.compactWidth = document->get("bounds")->getNumber("width");
    pack.compactVersion = document->getNumber("templateVersion", 1);
    pack.compactHeight = document->get("bounds")->getNumber("height");
    pack.bandWidth = pack.compactWidth;
    const std::function<void(const Json&)> walk = [&](const Json& layers) {
      for (const auto& layer : layers.asArray()) {
        if (layer.getString("type") == "text" && layer.get("text") && layer.get("text")->getString("field") == "name") pack.compactNamePx = layer.getNumber("fontSize");
        if (layer.getString("type") == "rect" && layer.getString("width") == "auto") pack.bandWidth = layer.getNumber("minWidth");
        if (const auto* children = layer.get("children")) walk(*children);
      }
    };
    walk(*document->get("layers"));
    packs.push_back(pack);
  }
  {
    size_t shipped = 0;  // every pack.json folder ships a compact plate
    for (const auto& entry : fs::directory_iterator(packsDir)) shipped += fs::exists(entry.path() / "pack.json") ? 1 : 0;
    ASSERT_EQ(shipped, packs.size()) << "a shipped pack has no tile-name-compact.json";
  }
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  {
    const auto u8 = packsDir.u8string();
    ASSERT_TRUE(graphics.loadBuiltInPacks(std::string(reinterpret_cast<const char*>(u8.data()), u8.size())));
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    bool ready = false;
    while (!ready && std::chrono::steady_clock::now() < limit) {
      graphics.observe({});
      const auto* rows = graphics.snapshot().get("templatePacks");
      ready = rows && rows->asArray().size() >= packs.size() &&
              std::all_of(rows->asArray().begin(), rows->asArray().end(), [](const Json& row) { return row.getString("state") == "ready"; });
      if (!ready) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(ready) << graphics.snapshot().get("templatePacks")->stringify();
  }
  ZoomEngineParticipant participant;
  participant.id = 44; participant.sourceGeneration = 1; participant.displayName = "Ada"; participant.hasVideo = true;
  VideoFrame video;
  video.participantId = "44"; video.sourceGeneration = 1; video.sourceEpoch = 1; video.frameId = 1;
  video.width = video.pixelWidth = video.height = video.pixelHeight = 1; video.pixelStride = 4;
  video.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 30, 170, 255});
  graphics.observeSources({participant}, 7, {video});
  const auto binding = *graphics.snapshot().get("sources")->asArray().front().get("identity");
  int sequence = 0;
  const auto command = [&](const std::string& type, const std::string& instanceId, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "pack-band-" + std::to_string(++sequence);
    payload["clientId"] = "tile-plate-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = instanceId;
    if (!payload.count("expectedRevision")) payload["expectedRevision"] = 1;
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  // The plan is the 1080 reference; the CPU readback is the 320 x 180 Program thumbnail (D3D11 has no full-size CPU readback),
  // so the plate box is judged there.
  constexpr int kWidth = 320, kHeight = 180;
  const double sx = kWidth / 1920.0, sy = kHeight / 1080.0;
  const auto wall = ownersWallRects();
  ASSERT_EQ(8u, wall.size());
  ASSERT_TRUE(std::abs(wall[0].width * 1920.0 - 273.77) < 0.05) << wall[0].width * 1920.0;
  const auto layerFor = [](const std::string& layerId, const std::string& participantId, CompositorLayerRect rect) {
    CompositorRenderPlanLayer layer;
    layer.layerId = layerId; layer.kind = "participant-video"; layer.participantId = participantId;
    layer.sourceId = "zoom:" + participantId; layer.rect = rect; layer.borderStyle = "none";
    return layer;
  };
  CompositorRenderPlan wallPlan; wallPlan.width = 1920; wallPlan.height = 1080;
  {
    CompositorRenderPlanLayer background;
    background.layerId = "background"; background.kind = "background"; background.hasFillColor = true; background.fillColor = "#101010";
    wallPlan.layers.push_back(background);
    int other = 45;
    for (size_t i = 0; i < wall.size(); ++i)
      wallPlan.layers.push_back(i == 0 ? layerFor("tile:44", "44", wall[i]) : layerFor("tile:" + std::to_string(other), std::to_string(other++), wall[i]));
  }
  const auto render = [&]() {
    auto plan = wallPlan; graphics.append(plan, false, {video});
    auto frame = compositor->render(plan, {video}); graphics.observe(frame); graphics.observeTiles(plan, nullptr);
    return frame.preview.bgra;
  };
  std::vector<uint8_t> bare;
  {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    int steady = 0;
    while (steady < 10 && std::chrono::steady_clock::now() < until) {
      auto next = compositor->render(wallPlan, {video}).preview.bgra;
      steady = !next.empty() && next == bare ? steady + 1 : 0;
      if (!next.empty()) bare = std::move(next);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  ASSERT_EQ(size_t(kWidth) * kHeight * 4, bare.size()) << bare.size();
  const auto differs = [&](const std::vector<uint8_t>& a, int x, int y) {
    const size_t i = (size_t(y) * kWidth + x) * 4;
    return std::abs(int(a[i]) - bare[i]) + std::abs(int(a[i + 1]) - bare[i + 1]) + std::abs(int(a[i + 2]) - bare[i + 2]) > 6;
  };
  // The owner's show palette (sanitized copy of their graphics document's palette).
  const Json::Object ownerPalette{{"brand.primary", "#091233E6"}, {"brand.secondary", "#E1E9F2FF"}, {"brand.accent", "#0727C1FF"},
      {"brand.surface", "#172433B3"}, {"brand.onPrimary", "#FFFFFFFF"}, {"brand.onPrimaryMuted", "#E1E9F2FF"},
      {"brand.onSecondary", "#111111FF"}, {"brand.onAccent", "#FFFFFFFF"}};
  const auto& tile = wall[0];
  const double scale = std::floor((tile.width * 1920.0 - 32.0) / 400.0 * 256.0) / 256.0;
  ASSERT_TRUE(std::abs(154.0 / 256.0 - scale) < 1e-12) << scale;
  std::string summary;
  for (const auto& pack : packs) {
    // The native rule (placeTileName): the compact plate as designed when its width plus the two insets fits the tile, else shrunk.
    const bool designed = pack.compactWidth + 32.0 <= tile.width * 1920.0;
    const double packScale = designed ? 1.0 : std::floor((tile.width * 1920.0 - 32.0) / pack.compactWidth * 256.0) / 256.0;
    const std::string variant = designed ? "compact" : "compact-scaled";
    if (!designed) EXPECT_EQ(400.0, pack.compactWidth) << pack.id << ": a shrunk plate here is the 400 px shipped shape";
    // Task 8.2: Studio Hour's compact plate is designed for this wall, so it is never shrunk here.
    if (pack.id == "studio-hour") EXPECT_TRUE(designed) << "studio-hour's " << pack.compactWidth << " px compact plate no longer fits the owner's tile";
    if (pack.id == "oh2") EXPECT_TRUE(designed) << "oh2's " << pack.compactWidth << " px compact plate no longer fits the owner's tile";
    const auto id = "plate-" + pack.id;
    // The pack's real pair: its full plate (560 px, never fits this tile) with its compact plate.
    ASSERT_TRUE(command("graphics-instance-create", id, {{"templateId", pack.id + "-tile-name"}, {"templateVersion", pack.compactVersion}, {"scope", "global"},
        {"slot", "tile-names"}, {"slotGroup", "tile-row"}, {"binding", binding}, {"palette", ownerPalette},
        {"fields", Json::Object{{"name", "Ada"}}},
        {"tile", Json::Object{{"compactTemplateId", pack.id + "-tile-name-compact"}, {"compactTemplateVersion", pack.compactVersion}}}}))
        << graphics.snapshot().get("lastResult")->stringify();
    const auto rowOf = [&]() -> Json {
      for (const auto& row : graphics.snapshot().get("instances")->asArray()) if (row.getString("instanceId") == id) return row;
      return Json();
    };
    ASSERT_TRUE(command("graphics-instance-trigger", id, {{"action", "show"}, {"expectedRevision", rowOf().getNumber("revision")}}))
        << pack.id << " " << graphics.snapshot().get("lastResult")->stringify();
    const double namePx = pack.compactNamePx * packScale;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::vector<uint8_t> pixels;
    while (std::chrono::steady_clock::now() < until) {
      pixels = render();
      const auto row = rowOf();
      const auto* tileState = row.get("tile");
      if (namePx < 16.0 && tileState && tileState->getString("state") == "too-small") break;
      if (row.getNumber("firstDrawSubmittedFrame") > 0 && tileState && tileState->getString("variant") == variant) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto settleBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(700);
    while (std::chrono::steady_clock::now() < settleBy) { pixels = render(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    pixels = render();
    ASSERT_EQ(bare.size(), pixels.size()) << pack.id << ": no full Program readback";
    const auto row = rowOf();
    const double plateW = pack.compactWidth * packScale, plateH = pack.compactHeight * packScale;
    const double left = tile.x * 1920.0 + 16, bottom = (tile.y + tile.height) * 1080.0 - 16;  // reference px
    if (!row.get("tile")) { EXPECT_TRUE(false) << pack.id << ": the plate has no tile state: " << row.stringify(); continue; }
    if (namePx < 16.0) {
      EXPECT_EQ("too-small", row.get("tile")->getString("state")) << pack.id << " " << row.stringify();
      bool any = false;
      for (int y = int((bottom - plateH) * sy); y <= int(bottom * sy); ++y)
        for (int x = int(left * sx); x <= int((left + plateW) * sx); ++x) any = any || differs(pixels, x, y);
      EXPECT_FALSE(any) << "a plate under the 16 px name floor drew";
      summary += " " + pack.id + "=too-small(" + std::to_string(namePx) + "px)";
    } else {
      EXPECT_EQ(variant, row.get("tile")->getString("variant")) << pack.id << " " << row.stringify();
      // "scale" is only reported for a shrunk plate (absent, i.e. 1, at the designed size).
      EXPECT_NEAR(packScale, row.get("tile")->getNumber("scale", 1.0), 1e-9) << pack.id;
      // The band: thumbnail pixels lying wholly inside the plate's 50-85 % columns and its middle half of rows are to the right
      // of "Ada" in every pack and inside any rounded end. Every one of them must be the plate, not the picture.
      // A plate that hugs "Ada" is only its minWidth wide, too few thumbnail columns at 50-85 %: it is judged from 25 % (its name
      // and the plate around it; either differs from the picture, bare picture does not).
      const double from = pack.bandWidth < pack.compactWidth ? 0.25 : 0.50;
      int inBand = 0, total = 0;
      for (int y = int(std::ceil((bottom - plateH * 0.75) * sy)); y + 1 <= int(std::floor((bottom - plateH * 0.25) * sy)); ++y)
        for (int x = int(std::ceil((left + pack.bandWidth * packScale * from) * sx)); x + 1 <= int(std::floor((left + pack.bandWidth * packScale * 0.85) * sx)); ++x) {
          ++total; inBand += differs(pixels, x, y) ? 1 : 0;
        }
      ASSERT_GE(total, 5) << pack.id;
      EXPECT_EQ(total, inBand) << pack.id << ": only " << inBand << " of " << total << " pixels right of the name are a band; the name is bare text";
      summary += " " + pack.id + "=band(" + variant + ", " + std::to_string(pack.compactWidth * packScale) + "px wide, " + std::to_string(namePx) + "px name)";
    }
    ASSERT_TRUE(command("graphics-instance-trigger", id, {{"action", "hide"}, {"expectedRevision", row.getNumber("revision")}}))
        << graphics.snapshot().get("lastResult")->stringify();
    const auto hiddenBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
    while (std::chrono::steady_clock::now() < hiddenBy) { render(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    ASSERT_TRUE(command("graphics-instance-remove", id, {{"expectedRevision", rowOf().getNumber("revision")}}))
        << graphics.snapshot().get("lastResult")->stringify();
    for (int i = 0; i < 20; ++i) { render(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
  }
  std::fprintf(stderr, "[pack-band] owner wall scale %.7f:%s\n", scale, summary.c_str());
}

// P4 Task 3 fix round 1: Take transitions on real Program pixels. In a fade
// between tile sizes the plate fades out on the old tile and in on the new
// one (nothing at the hand-over); in a dip it is never drawn over the dip
// colour.
TEST(GraphicsCompositionPixel, TilePlatesFadeWithTheirTileThroughFadeAndDipTakes) {
  using corevideo::rpc::Json;
  using namespace corevideo::modules;
  auto compositor = createGraphicsTestCompositor();
  ASSERT_NE(compositor, nullptr);
  corevideo::graphics::GraphicsInstances graphics{"test-core"};
  ZoomEngineParticipant participant;
  participant.id = 44; participant.sourceGeneration = 1; participant.displayName = "Ada"; participant.hasVideo = true;
  VideoFrame video;
  video.participantId = "44"; video.sourceGeneration = 1; video.sourceEpoch = 1; video.frameId = 1;
  video.width = video.pixelWidth = video.height = video.pixelHeight = 1; video.pixelStride = 4;
  video.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 30, 170, 255});
  graphics.observeSources({participant}, 7, {video});
  int sequence = 0;
  const auto command = [&](const std::string& type, const std::string& instanceId, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "tile-take-" + std::to_string(++sequence);
    payload["clientId"] = "tile-plate-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = instanceId;
    if (!payload.count("expectedRevision")) payload["expectedRevision"] = 1;
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto manifest = [](const std::string& id, const std::string& tileName, int width, int height) {
    const auto w = std::to_string(width), h = std::to_string(height);
    return R"({"schemaVersion":1,"templateId":")" + id + R"(","templateVersion":1,"name":")" + id +
        R"(","family":"lower-third","canvas":{"width":1920,"height":1080},"bounds":{"width":)" + w + R"(,"height":)" + h +
        R"(},"metadata":{"tileName":")" + tileName + R"("},"brandTokens":["brand.primary","brand.onPrimary","brand.fontBody"],)" +
        R"("fields":[{"id":"name","type":"string","default":"Guest","required":true,"bindable":true,"maxLength":128}],)" +
        R"("layers":[{"id":"plate","type":"rect","x":0,"y":0,"width":)" + w + R"(,"height":)" + h + R"(,"fill":{"token":"brand.primary"}},)" +
        R"({"id":"name-label","type":"text","text":{"field":"name"},"x":12,"y":4,"width":)" + std::to_string(width - 24) +
        R"(,"height":36,"font":{"token":"brand.fontBody"},"fontWeight":600,"fontSize":24,"lineHeight":1.2,"color":{"token":"brand.onPrimary"},"align":"left","maxLines":1,"overflow":"ellipsis"}],)" +
        R"("animations":{"in":{"type":"fade","durationMs":100,"easing":"ease-out"},"out":{"type":"fade","durationMs":100,"easing":"ease-in"}},"defaultPlacement":{"anchor":"lower-left","x":16,"y":-16,"scale":1}})";
  };
  const auto installed = [&](const std::string& id) {
    const auto& rows = graphics.snapshot().get("templates")->asArray();
    return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.getString("templateId") == id; });
  };
  for (const auto& [id, tileName, width, height] : {std::tuple{std::string("take-tile-full"), std::string("full"), 558, 84},
                                                     std::tuple{std::string("take-tile-compact"), std::string("compact"), 396, 54}}) {
    ASSERT_TRUE(command("graphics-template-install", "installer", {{"manifest", manifest(id, tileName, width, height)}}));
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!installed(id) && std::chrono::steady_clock::now() < limit) { graphics.observe({}); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    ASSERT_TRUE(installed(id)) << id << " " << graphics.snapshot().get("lastResult")->stringify();
  }
  constexpr int kWidth = 320, kHeight = 180;  // the readback size
  const auto layerFor = [](const std::string& layerId, const std::string& participantId, CompositorLayerRect rect, float opacity, int order) {
    CompositorRenderPlanLayer layer;
    layer.layerId = layerId; layer.kind = "participant-video"; layer.participantId = participantId;
    layer.sourceId = "zoom:" + participantId; layer.rect = rect; layer.borderStyle = "none"; layer.opacity = opacity; layer.order = order;
    return layer;
  };
  const auto planOf = [&](std::vector<CompositorRenderPlanLayer> layers) {
    CompositorRenderPlan plan; plan.width = kWidth; plan.height = kHeight;
    CompositorRenderPlanLayer background;
    background.layerId = "background"; background.kind = "background"; background.hasFillColor = true; background.fillColor = "#101010";
    background.order = -1;
    plan.layers.push_back(background);
    for (auto& layer : layers) plan.layers.push_back(std::move(layer));
    return plan;
  };
  const CompositorLayerRect outTile{0.f, 0.f, .5f, .5f}, inTile{2.f / 3.f, 2.f / 3.f, 1.f / 3.f, 1.f / 3.f};  // a 4-up tile to a 9-up tile
  const auto fadeAt = [&](float p) {
    return planOf({layerFor("take-out:route:44", "44", outTile, 1.f - p, 1), layerFor("take-out:route:45", "45", {.5f, 0, .5f, .5f}, 1.f - p, 2),
        layerFor("take-in:route:45", "45", {0, .5f, .25f, .25f}, p, 100001), layerFor("take-in:route:44", "44", inTile, p, 100002)});
  };
  const auto dipAt = [&](float p) {
    CompositorRenderPlanLayer dip;
    dip.layerId = "take-dip:op"; dip.kind = "tiles-background"; dip.order = 100000; dip.rect = {0, 0, 1, 1};
    dip.hasFillColor = true; dip.fillColor = "#FFFFFF"; dip.opacity = std::min(1.f, p * 2.f);
    const float in = p <= .5f ? 0.f : (p - .5f) * 2.f;
    return planOf({layerFor("take-out:route:44", "44", outTile, 1.f, 1), layerFor("take-out:route:45", "45", {.5f, 0, .5f, .5f}, 1.f, 2), dip,
        layerFor("take-in:route:45", "45", {0, .5f, .5f, .5f}, in, 200001), layerFor("take-in:route:44", "44", inTile, in, 200002)});
  };
  const auto render = [&](const CompositorRenderPlan& base) {
    auto plan = base; graphics.append(plan, false, {video});
    auto frame = compositor->render(plan, {video}); graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto bare = [&](const CompositorRenderPlan& plan) { return compositor->render(plan, {video}).preview.bgra; };
  const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  const auto binding = *graphics.snapshot().get("sources")->asArray().front().get("identity");
  ASSERT_TRUE(command("graphics-instance-create", "plate-a", {{"templateId", "take-tile-full"}, {"templateVersion", 1}, {"scope", "global"},
      {"slot", "tile-names"}, {"slotGroup", "tile-row"}, {"binding", binding}, {"fields", Json::Object{{"name", "Ada"}}},
      {"tile", Json::Object{{"compactTemplateId", "take-tile-compact"}, {"compactTemplateVersion", 1}}}}))
      << graphics.snapshot().get("lastResult")->stringify();
  ASSERT_TRUE(command("graphics-instance-trigger", "plate-a", {{"action", "show"}}));
  const auto settled = fadeAt(0.f);
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (row().getNumber("firstDrawSubmittedFrame") == 0 && std::chrono::steady_clock::now() < limit) {
    render(settled); std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_GT(row().getNumber("firstDrawSubmittedFrame"), 0) << row().stringify();
  const auto settleBy = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
  while (std::chrono::steady_clock::now() < settleBy) { render(settled); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
  // Changed pixels, and whether all of them lie inside `rect`.
  struct Diff { int count = 0; bool allInside = true; };
  const auto diff = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, CompositorLayerRect rect) {
    Diff out;
    if (a.size() != b.size() || a.size() != size_t(kWidth) * kHeight * 4) { out.allInside = false; return out; }
    for (int y = 0; y < kHeight; ++y) for (int x = 0; x < kWidth; ++x) {
      const size_t i = (size_t(y) * kWidth + x) * 4;
      if (std::abs(int(a[i]) - b[i]) + std::abs(int(a[i + 1]) - b[i + 1]) + std::abs(int(a[i + 2]) - b[i + 2]) <= 6) continue;
      ++out.count;
      if (x < rect.x * kWidth - 1 || x > (rect.x + rect.width) * kWidth || y < rect.y * kHeight - 1 || y > (rect.y + rect.height) * kHeight)
        out.allInside = false;
    }
    return out;
  };
  // Fade: before the hand-over the plate shows only on the outgoing tile, at
  // the hand-over nowhere, after it only on the incoming tile.
  auto d = diff(render(fadeAt(.3f)), bare(fadeAt(.3f)), outTile);
  EXPECT_GT(d.count, 0); EXPECT_TRUE(d.allInside) << "fade 0.3: plate outside the outgoing tile";
  EXPECT_TRUE(render(fadeAt(.5f)) == bare(fadeAt(.5f))) << "fade hand-over: the plate must be invisible";
  d = diff(render(fadeAt(.7f)), bare(fadeAt(.7f)), inTile);
  EXPECT_GT(d.count, 0); EXPECT_TRUE(d.allInside) << "fade 0.7: plate outside the incoming tile";
  // Dip: fading with the outgoing picture, never over the opaque dip colour.
  d = diff(render(dipAt(.25f)), bare(dipAt(.25f)), outTile);
  EXPECT_GT(d.count, 0); EXPECT_TRUE(d.allInside) << "dip 0.25: plate outside the outgoing tile";
  EXPECT_TRUE(render(dipAt(.5f)) == bare(dipAt(.5f))) << "a plate floated over the dip colour";
  d = diff(render(dipAt(.75f)), bare(dipAt(.75f)), inTile);
  EXPECT_GT(d.count, 0); EXPECT_TRUE(d.allInside) << "dip 0.75: plate outside the incoming tile";
}

// P4 Task 4: tile presence fades on real Program pixels, in MediaCore's order
// (append, render, observeTiles, observe). A person leaving the scene fades
// their plate out over 200 ms where it was; a person arriving fades it in.
// Halfway through either fade the plate's contribution is about half; at the
// end Program is byte-identical to the bare scene (out) or to the settled
// frame (in). The Program revision never changes.
TEST(GraphicsCompositionPixel, TilePlatesFadeInAndOutOverTwoHundredMillisecondsAsTheirPersonComesAndGoes) {
  using corevideo::rpc::Json;
  using namespace corevideo::modules;
  auto compositor = createGraphicsTestCompositor();
  ASSERT_NE(compositor, nullptr);
  double clock = 0;
  corevideo::graphics::GraphicsInstances graphics{"test-core", [&clock] { return clock; }};
  ZoomEngineParticipant participant;
  participant.id = 44; participant.sourceGeneration = 1; participant.displayName = "Ada"; participant.hasVideo = true;
  VideoFrame video;
  video.participantId = "44"; video.sourceGeneration = 1; video.sourceEpoch = 1; video.frameId = 1;
  video.width = video.pixelWidth = video.height = video.pixelHeight = 1; video.pixelStride = 4;
  video.pixels = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{20, 30, 170, 255});
  graphics.observeSources({participant}, 7, {video});
  int sequence = 0;
  const auto command = [&](const std::string& type, const std::string& instanceId, Json::Object payload) {
    payload["schemaVersion"] = 1; payload["requestId"] = "tile-fade-" + std::to_string(++sequence);
    payload["clientId"] = "tile-plate-qa"; payload["coreEpoch"] = "test-core"; payload["instanceId"] = instanceId;
    if (!payload.count("expectedRevision")) payload["expectedRevision"] = 1;
    return graphics.apply(Json::Object{{"type", type}, {"graphics", std::move(payload)}});
  };
  const auto manifest = [](const std::string& id, const std::string& tileName, int width, int height) {
    const auto w = std::to_string(width), h = std::to_string(height);
    return R"({"schemaVersion":1,"templateId":")" + id + R"(","templateVersion":1,"name":")" + id +
        R"(","family":"lower-third","canvas":{"width":1920,"height":1080},"bounds":{"width":)" + w + R"(,"height":)" + h +
        R"(},"metadata":{"tileName":")" + tileName + R"("},"brandTokens":["brand.primary","brand.onPrimary","brand.fontBody"],)" +
        R"("fields":[{"id":"name","type":"string","default":"Guest","required":true,"bindable":true,"maxLength":128}],)" +
        R"("layers":[{"id":"plate","type":"rect","x":0,"y":0,"width":)" + w + R"(,"height":)" + h + R"(,"fill":{"token":"brand.primary"}},)" +
        R"({"id":"name-label","type":"text","text":{"field":"name"},"x":12,"y":4,"width":)" + std::to_string(width - 24) +
        R"(,"height":36,"font":{"token":"brand.fontBody"},"fontWeight":600,"fontSize":24,"lineHeight":1.2,"color":{"token":"brand.onPrimary"},"align":"left","maxLines":1,"overflow":"ellipsis"}],)" +
        R"("animations":{"in":{"type":"none"},"out":{"type":"none"}},"defaultPlacement":{"anchor":"lower-left","x":16,"y":-16,"scale":1}})";
  };
  const auto installed = [&](const std::string& id) {
    const auto& rows = graphics.snapshot().get("templates")->asArray();
    return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.getString("templateId") == id; });
  };
  for (const auto& [id, tileName, width, height] : {std::tuple{std::string("fade-tile-full"), std::string("full"), 558, 84},
                                                     std::tuple{std::string("fade-tile-compact"), std::string("compact"), 396, 54}}) {
    ASSERT_TRUE(command("graphics-template-install", "installer", {{"manifest", manifest(id, tileName, width, height)}}));
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!installed(id) && std::chrono::steady_clock::now() < limit) { graphics.observe({}); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    ASSERT_TRUE(installed(id)) << id << " " << graphics.snapshot().get("lastResult")->stringify();
  }
  constexpr int kWidth = 320, kHeight = 180;  // the readback size
  const auto layerFor = [](const std::string& layerId, const std::string& participantId, CompositorLayerRect rect) {
    CompositorRenderPlanLayer layer;
    layer.layerId = layerId; layer.kind = "participant-video"; layer.participantId = participantId;
    layer.sourceId = "zoom:" + participantId; layer.rect = rect; layer.borderStyle = "none";
    return layer;
  };
  const auto planOf = [&](std::vector<CompositorRenderPlanLayer> layers) {
    CompositorRenderPlan plan; plan.width = kWidth; plan.height = kHeight;
    CompositorRenderPlanLayer background;
    background.layerId = "background"; background.kind = "background"; background.hasFillColor = true; background.fillColor = "#101010";
    plan.layers.push_back(background);
    for (auto& layer : layers) plan.layers.push_back(std::move(layer));
    return plan;
  };
  const CompositorLayerRect adaTile{.5f, .5f, .5f, .5f};
  const auto withAda = planOf({layerFor("route:45", "45", {0, 0, .5f, .5f}), layerFor("route:46", "46", {.5f, 0, .5f, .5f}),
      layerFor("route:47", "47", {0, .5f, .5f, .5f}), layerFor("route:44", "44", adaTile)});
  // Without Ada: her quadrant is a plain colour (not a tile), so the plate
  // fading out there shows against the same kind of picture it sat on.
  CompositorRenderPlanLayer quadrant;
  quadrant.layerId = "panel"; quadrant.kind = "background"; quadrant.hasFillColor = true; quadrant.fillColor = "#AA1E14";  // the colour of her picture (BGRA 20, 30, 170)
  quadrant.rect = adaTile;
  const auto withoutAda = planOf({layerFor("route:45", "45", {0, 0, .5f, .5f}), layerFor("route:46", "46", {.5f, 0, .5f, .5f}),
      layerFor("route:47", "47", {0, .5f, .5f, .5f}), quadrant});
  // One Program tick at the current clock.
  const auto tick = [&](const CompositorRenderPlan& base) {
    auto plan = base; graphics.append(plan, false, {video});
    auto frame = compositor->render(plan, {video});
    graphics.observeTiles(plan);
    graphics.observe(frame);
    return frame.preview.bgra;
  };
  const auto bare = [&](const CompositorRenderPlan& plan) { return compositor->render(plan, {video}).preview.bgra; };
  // The plate's contribution: the summed byte difference from the bare scene.
  const auto contribution = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    double sum = 0;
    if (a.size() != b.size()) return -1.0;
    for (size_t i = 0; i < a.size(); i += 4) sum += std::abs(int(a[i]) - b[i]) + std::abs(int(a[i + 1]) - b[i + 1]) + std::abs(int(a[i + 2]) - b[i + 2]);
    return sum;
  };
  const auto row = [&]() -> const Json& { return graphics.snapshot().get("instances")->asArray().front(); };
  const auto binding = *graphics.snapshot().get("sources")->asArray().front().get("identity");
  ASSERT_TRUE(command("graphics-instance-create", "plate-a", {{"templateId", "fade-tile-full"}, {"templateVersion", 1}, {"scope", "global"},
      {"slot", "tile-names"}, {"slotGroup", "tile-row"}, {"binding", binding}, {"fields", Json::Object{{"name", "Ada"}}},
      {"tile", Json::Object{{"compactTemplateId", "fade-tile-compact"}, {"compactTemplateVersion", 1}}}}))
      << graphics.snapshot().get("lastResult")->stringify();
  ASSERT_TRUE(command("graphics-instance-trigger", "plate-a", {{"action", "show"}}));
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (row().getNumber("firstDrawSubmittedFrame") == 0 && std::chrono::steady_clock::now() < limit) {
    clock += 16; tick(withAda); std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ASSERT_GT(row().getNumber("firstDrawSubmittedFrame"), 0) << row().stringify();
  clock += 1000;
  const auto settled = tick(withAda);
  const double full = contribution(settled, bare(withAda));
  ASSERT_GT(full, 0) << "the plate never reached Program";
  const double programRevision = row().getNumber("programRevision");
  // Ada leaves at T (this tick still draws her plate where it was, then observes her absence).
  const double leftAt = clock += 16;
  EXPECT_GT(contribution(tick(withoutAda), bare(withoutAda)), 0.9 * full);
  clock = leftAt + 100;
  const double halfOut = contribution(tick(withoutAda), bare(withoutAda));
  EXPECT_GT(halfOut, 0.35 * full) << "fade out at 100 ms: " << halfOut << " of " << full;
  EXPECT_LT(halfOut, 0.65 * full) << "fade out at 100 ms: " << halfOut << " of " << full;
  clock = leftAt + 200;
  EXPECT_TRUE(tick(withoutAda) == bare(withoutAda)) << "the plate is still visible 200 ms after its person left";
  // Ada comes back at T2 (that tick has nothing yet; it observes her).
  clock += 1000;
  const double backAt = clock;
  EXPECT_TRUE(tick(withAda) == bare(withAda)) << "a plate popped in before its fade";
  clock = backAt + 100;
  const double halfIn = contribution(tick(withAda), bare(withAda));
  EXPECT_GT(halfIn, 0.35 * full) << "fade in at 100 ms: " << halfIn << " of " << full;
  EXPECT_LT(halfIn, 0.65 * full) << "fade in at 100 ms: " << halfIn << " of " << full;
  clock = backAt + 200;
  EXPECT_TRUE(tick(withAda) == settled) << "the plate is not fully back 200 ms after its person returned";
  EXPECT_EQ(programRevision, row().getNumber("programRevision"));
}

#if COREVIDEO_WITH_METAL
// Metal graphics backend G2 acceptance through the real core: the Metal core
// advertises graphics-instances, refuses nothing as backend-not-built, and a
// cued lower third, shown, reaches Program pixels INSIDE its placement only.
// compact-solid is a lower-third family template anchored lower-left, so its
// pixels are in the lower half; the top 40% of Program must not change.
TEST(GraphicsRpcPixel, MetalCoreAdvertisesGraphicsAndACuedLowerThirdReachesProgramPixels) {
  auto modules = corevideo::modules::createStubModules();
  modules.compositor = createGraphicsTestCompositor();
  ASSERT_NE(modules.compositor, nullptr);
  corevideo::core::MediaCore core(std::move(modules));
  corevideo::rpc::JsonRpcServer server(core);
  using corevideo::rpc::Json;
  const auto state = [&] {
    auto response = server.handle(Json::Object{{"id", "tick"}, {"type", "media-core-sync"}, {"commands", Json::Array{}}});
    return response.get("snapshot") ? *response.get("snapshot") : Json{};
  };
  const auto initial = state();
  const auto& capabilities = initial.get("profile")->get("capabilities")->asArray();
  EXPECT_TRUE(std::any_of(capabilities.begin(), capabilities.end(), [](const Json& c) { return c.asString() == "graphics-instances"; }))
      << "a Metal core must advertise graphics-instances";
  const auto epoch = initial.get("graphics")->getString("coreEpoch");
  int sequence = 0;
  const auto command = [&](const std::string& type, Json::Object payload) {
    const auto operation = "metal-" + std::to_string(++sequence);
    payload["schemaVersion"] = 1; payload["requestId"] = operation; payload["clientId"] = "metal-g2";
    payload["coreEpoch"] = epoch; payload["instanceId"] = "guest";
    auto response = server.handle(Json::Object{{"id", operation}, {"type", type}, {"graphics", std::move(payload)}});
    const auto* snapshot = response.get("snapshot");
    EXPECT_NE(snapshot, nullptr);
    if (!snapshot) return Json{};
    for (const auto& failure : snapshot->get("commandProtocolFailures")->asArray())
      EXPECT_NE(failure.asString(), "graphics-instance-backend-not-built") << type;
    EXPECT_TRUE(snapshot->get("graphics")->get("lastResult")->get("accepted")->asBool()) << type;
    return *snapshot;
  };
  const auto blank = corevideo::modules::base64Decode(initial.get("programFramePreview")->getString("bgraBase64"));
  const int width = int(initial.get("programFramePreview")->getNumber("width"));
  const int height = int(initial.get("programFramePreview")->getNumber("height"));
  ASSERT_EQ(blank.size(), size_t(width) * height * 4);
  command("graphics-instance-create", {{"templateId", "compact-solid"}, {"templateVersion", 1}, {"scope", "global"},
      {"fields", Json::Object{{"name", "Metal guest"}, {"title", "On Program"}}},
      {"animations", Json::Object{{"in", Json::Object{{"type", "none"}}}, {"out", Json::Object{{"type", "none"}}}}}});
  command("graphics-instance-cue", {{"expectedRevision", 1}});
  Json cued;
  const auto cueLimit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  do { cued = state(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
  while (cued.get("graphics")->get("instances")->asArray().front().getNumber("cueRevision") != 1 &&
         std::chrono::steady_clock::now() < cueLimit);
  ASSERT_EQ(1., cued.get("graphics")->get("instances")->asArray().front().getNumber("cueRevision"));
  EXPECT_EQ(blank, corevideo::modules::base64Decode(cued.get("programFramePreview")->getString("bgraBase64")))
      << "a cue alone must not reach Program";
  command("graphics-instance-trigger", {{"expectedRevision", 1}, {"target", "cue"}, {"action", "show"}});
  Json onAir;
  const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  do { onAir = state(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
  while (onAir.get("graphics")->get("instances")->asArray().front().getNumber("firstDrawSubmittedFrame") == 0 &&
         std::chrono::steady_clock::now() < limit);
  const auto& row = onAir.get("graphics")->get("instances")->asArray().front();
  ASSERT_GT(row.getNumber("firstDrawSubmittedFrame"), 0.);
  EXPECT_EQ("metal", row.get("programResource")->getString("backend"));
  const auto pixels = corevideo::modules::base64Decode(onAir.get("programFramePreview")->getString("bgraBase64"));
  ASSERT_EQ(pixels.size(), blank.size());
  int changedTop = 0, changedBottom = 0;
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      const size_t at = (size_t(y) * width + x) * 4;
      if (!std::equal(pixels.begin() + at, pixels.begin() + at + 3, blank.begin() + at))
        (y < height * 2 / 5 ? changedTop : changedBottom)++;
    }
  EXPECT_EQ(changedTop, 0) << "a lower third changed pixels in the top of Program";
  EXPECT_GT(changedBottom, 200) << "the shown graphic never reached Program";
}
#endif  // COREVIDEO_WITH_METAL

#endif
