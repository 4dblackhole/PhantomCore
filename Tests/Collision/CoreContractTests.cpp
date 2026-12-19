#include "CoreContractTests.h"
#include "TestVisual2DRenderer.h"
#include "PhantomCore.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace PhantomCore;

namespace
{
    constexpr float NotANumber = std::numeric_limits<float>::quiet_NaN();

    // A Shape that hands its mesh data to SetMeshData, which only a shape's own constructor may call.
    class MeshDataShape final : public Shape
    {
    public:
        MeshDataShape(std::vector<VertexAttributes> vertices, std::vector<std::uint32_t> indices)
        {
            SetMeshData(std::move(vertices), std::move(indices));
        }
    };

    // Runs while the owner's Update runs, and starts a second Update of the same tree.
    class Reenter final : public Visual2DComponent
    {
    public:
        explicit Reenter(Visual2DCanvas& canvas) : canvas_(canvas) {}
        void Update(double) override
        {
            canvas_.Update(0.01);
        }

    private:
        Visual2DCanvas& canvas_;
    };

    // One case per contract of the Core System, Visual2D and Geometry features that ends the process.
    const auto Cases = std::to_array<ContractCase>({
        {"camera-field-of-view", "The camera vertical field of view is invalid.",
         [] { Camera().SetVerticalFieldOfViewRadians(0.0F); }},
        {"camera-perspective", "Perspective camera parameters are invalid.",
         [] { Camera().SetPerspective(HalfPi, 0.0F, 0.1F, 100.0F); }},
        {"camera-orthographic", "Orthographic camera parameters are invalid.",
         [] { Camera().SetOrthographic(0.0F, 10.0F, 0.0F, 10.0F); }},
        {"camera-aspect-ratio", "The camera perspective aspect ratio is invalid.",
         [] { Camera().SetPerspectiveAspectRatio(0.0F); }},

#ifndef PHANTOMCORE_CPU_TESTS
        // MeshInstance is built into the SDK library, which the CPU test program does not link; the device test
        // program runs these.
        {"mesh-null-mesh", "A MeshInstance mesh cannot be null.", [] { MeshInstance().SetMesh(nullptr); }},
        {"mesh-null-material", "A MeshInstance material cannot be null.", [] { MeshInstance().SetMaterial(nullptr); }},
        {"mesh-bounds-without-mesh", "MeshInstance must have a mesh before reading its bounds.",
         [] { static_cast<void>(MeshInstance().LocalBoundingSphere()); }},
        {"mesh-submit-not-ready", "MeshInstance must have a mesh and material before Submit.",
         []
         {
             Camera camera;
             const RenderContext context{};
             MeshInstance().Submit(context, camera);
         }},
#endif

        {"transform-cycle", "A transform hierarchy cannot contain a cycle.",
         []
         {
             TransformNode parent;
             TransformNode child;
             child.SetParent(&parent);
             parent.SetParent(&child);
         }},

        {"manager-initialized-twice", "ScreenVisual2DManager is already initialized.",
         []
         {
             test_support::TestVisual2DRenderer renderer;
             ScreenVisual2DManager manager;
             manager.Initialize(renderer, {1280.0F, 720.0F});
             manager.Initialize(renderer, {1280.0F, 720.0F});
         }},
        {"manager-canvas-before-initialize", "ScreenVisual2DManager must be initialized before use.",
         [] { static_cast<void>(ScreenVisual2DManager().CreateCanvas()); }},
        {"manager-image-before-initialize", "ScreenVisual2DManager must be initialized before use.",
         [] { static_cast<void>(ScreenVisual2DManager().TryLeaseImage("images/test.png")); }},
        {"manager-pixel-image-before-initialize", "Pixel images require an initialized Visual2D manager.",
         []
         {
             const std::array<std::uint8_t, 4> pixel{};
             static_cast<void>(ScreenVisual2DManager().LeasePixelImage(1, 1, pixel));
         }},

        {"canvas-reference-size", "A Visual2D Canvas requires a positive reference size.",
         [] { Visual2DCanvas canvas({0.0F, 720.0F}); }},
        {"canvas-viewport-size", "A Visual2D viewport requires a positive size.",
         [] { Visual2DCanvas().SetViewportSize({0.0F, 0.0F}); }},
        {"canvas-fixed-size", "A fixed Visual2D Canvas requires a positive size.",
         [] { Visual2DCanvas().SetFixedLogicalSize({-1.0F, 1.0F}); }},

        {"sprite-corner-radius", "A Sprite corner radius must be finite and non-negative.",
         [] { SpriteVisualComponent().SetCornerRadius(-1.0F); }},
        {"text-memory-font", "Visual2D memory fonts require their bytes.",
         []
         {
             TextFont font;
             font.source = TextFontSource::Memory;
             TextVisualComponent().SetFont(font);
         }},
        {"text-named-font", "Visual2D system and file fonts require a name or path.",
         []
         {
             TextFont font;
             font.source = TextFontSource::System;
             TextVisualComponent().SetFont(font);
         }},
        {"text-font-size", "Visual2D font size must be positive.", [] { TextVisualComponent().SetFontSize(0.0F); }},
        {"text-font-weight", "Visual2D font weight must be in 1..999.",
         [] { TextVisualComponent().SetFontWeight(1000); }},
        {"text-content-bounds", "Visual2D text bounds must be finite and non-negative.",
         [] { TextVisualComponent().SetContentBounds({0.0F, 0.0F, -1.0F, 1.0F}); }},
        {"text-offset", "Visual2D text offset must be finite.",
         [] { TextVisualComponent().SetTextOffset({NotANumber, 0.0F}); }},
        {"text-repeat-offset", "Visual2D repeat offset must be finite.",
         [] { TextVisualComponent().SetRepeatOffset(Point{0.0F, NotANumber}); }},
        {"collider-rectangle-bounds", "A Visual2D collider requires finite non-negative bounds.",
         [] { RectangleCollider2DComponent().SetLocalBounds({0.0F, 0.0F, -1.0F, 1.0F}); }},
        {"collider-circle", "A Visual2D circle collider requires finite values.",
         [] { [[maybe_unused]] const CircleCollider2DComponent made({0.0F, 0.0F}, -1.0F); }},
        {"collider-circle-set", "A Visual2D circle collider requires finite values.",
         [] { CircleCollider2DComponent({0.0F, 0.0F}, 1.0F).SetCircle({NotANumber, 0.0F}, 1.0F); }},
        {"collider-custom", "A custom Visual2D collider requires a hit-test strategy.",
         [] { [[maybe_unused]] const CustomCollider2DComponent made(HitTestHandler{}); }},
        {"collider-custom-set", "A custom Visual2D collider requires a hit-test strategy.",
         [] { CustomCollider2DComponent([](const Visual2DNode&, Point) { return false; }).SetHandler({}); }},

        {"node-recursive-update", "A Visual2D tree cannot be updated recursively.",
         []
         {
             Visual2DCanvas canvas;
             canvas.Root().CreateChild("first").AddComponent<Reenter>(canvas);
             canvas.Update(0.01);
         }},
        {"node-position", "Visual2D position must be finite.",
         []
         {
             NodeIdSource ids;
             Visual2DNode(ids).SetPosition({NotANumber, 0.0F});
         }},
        {"node-size", "Visual2D node size must be finite and non-negative.",
         []
         {
             NodeIdSource ids;
             Visual2DNode(ids).SetSize({-1.0F, 1.0F});
         }},
        {"node-pivot", "Visual2D pivot must be finite.",
         []
         {
             NodeIdSource ids;
             Visual2DNode(ids).SetPivot({0.0F, NotANumber});
         }},
        {"node-bounds", "Visual2D bounds must be finite and non-negative.",
         []
         {
             NodeIdSource ids;
             Visual2DNode(ids).SetBounds({0.0F, 0.0F, 1.0F, -1.0F});
         }},
        {"node-clip", "Visual2D clip bounds must be finite and non-negative.",
         []
         {
             NodeIdSource ids;
             Visual2DNode(ids).SetClipRect({0.0F, 0.0F, -1.0F, 1.0F});
         }},
        {"node-null-child", "A Visual2D child must be non-null and unattached.",
         []
         {
             NodeIdSource ids;
             Visual2DNode(ids).AddChild(nullptr);
         }},
        {"node-attached-child", "A Visual2D child must be non-null and unattached.",
         []
         {
             NodeIdSource ids;
             Visual2DNode root(ids);
             Visual2DNode& child = root.CreateChild("child");
             Visual2DNode other(ids);
             // The child already has a parent; giving it to another node is a broken contract.
             other.AddChild(std::unique_ptr<Visual2DNode>(&child));
         }},
        {"node-other-id-source", "A Visual2D child must take its id from its parent's NodeIdSource.",
         []
         {
             NodeIdSource first;
             NodeIdSource second;
             Visual2DNode(first).AddChild(std::make_unique<Visual2DNode>(second));
         }},
        {"node-component-twice", "A Visual2D node cannot contain the same component type twice.",
         []
         {
             NodeIdSource ids;
             Visual2DNode node(ids);
             node.AddComponent<SpriteVisualComponent>();
             node.AddComponent<SpriteVisualComponent>();
         }},

        {"scroll-content-length", "A scroll view's content length must be finite and non-negative.",
         [] { ScrollViewComponent(ScrollAxis::Vertical).SetContentLength(-1.0F); }},
        {"scroll-viewport-length", "A scroll view's viewport length must be finite and non-negative.",
         [] { ScrollViewComponent(ScrollAxis::Vertical).SetViewportLength(NotANumber); }},
        {"scroll-wheel-step", "A scroll view's wheel step must be finite and non-negative.",
         [] { ScrollViewComponent(ScrollAxis::Horizontal).SetWheelStep(-1.0F); }},

        {"surface-plane-size", "A plane UI surface requires a finite positive size.",
         [] { [[maybe_unused]] const PlaneVisual2DSurface made(0.0F, 1.0F, IdentityMatrix()); }},
        {"surface-world-canvas-null", "A world-space canvas requires a UI surface.",
         [] { [[maybe_unused]] const WorldSpaceVisual2DCanvas made({100.0F, 100.0F}, nullptr); }},
        {"surface-set-null", "A UI surface cannot be null.",
         [] { WorldSpaceVisual2DCanvas({100.0F, 100.0F}, std::make_unique<PlaneVisual2DSurface>(1.0F, 1.0F, IdentityMatrix())).SetSurface(nullptr); }},

        {"shape-cube-side", "CubeShape side length must be positive.", [] { [[maybe_unused]] const CubeShape made(0.0F); }},
        {"shape-curved-size", "CurvedRectangleShape width and height must be positive.",
         [] { [[maybe_unused]] const CurvedRectangleShape made(0.0F, 1.0F, 0.5F, 8); }},
        {"shape-curved-curvature", "CurvedRectangleShape curvature must be between zero and pi.",
         [] { [[maybe_unused]] const CurvedRectangleShape made(1.0F, 1.0F, 0.0F, 8); }},
        {"shape-curved-segments", "CurvedRectangleShape requires at least one segment.",
         [] { [[maybe_unused]] const CurvedRectangleShape made(1.0F, 1.0F, 0.5F, 0); }},
        {"shape-rectangle-size", "RectangleShape width and height must be positive.",
         [] { [[maybe_unused]] const RectangleShape made(1.0F, 0.0F); }},
        {"shape-sphere-radius", "SphereShape radius must be positive.", [] { [[maybe_unused]] const SphereShape made(0.0F, 8, 8); }},
        {"shape-sphere-tessellation", "SphereShape requires at least 3 slices and 2 stacks.",
         [] { [[maybe_unused]] const SphereShape made(1.0F, 2, 8); }},
        {"shape-sphere-vertex-count", "SphereShape contains too many vertices for 32-bit indices.",
         [] { [[maybe_unused]] const SphereShape made(1.0F, 70000, 70000); }},
        {"shape-mesh-empty", "Shape mesh data must contain vertices and indices.",
         [] { [[maybe_unused]] const MeshDataShape made({}, {}); }},
        {"shape-mesh-index", "Shape mesh data contains an out-of-range index.",
         [] { [[maybe_unused]] const MeshDataShape made({VertexAttributes{}, VertexAttributes{}, VertexAttributes{}}, {0, 1, 3}); }},
    });
} // namespace

std::span<const ContractCase> CoreContractCases()
{
    return Cases;
}

int TestCoreContracts()
{
    return BreaksEveryContract(Cases, "Core contracts") ? 0 : 1;
}
