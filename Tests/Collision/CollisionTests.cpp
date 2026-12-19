#include "CollisionTests.h"
#include "CoreContractTests.h"
#include "TestVisual2DRenderer.h"
#include "Visual2DUpdateTests.h"
#include "../App/InputStateTests.h"
#include "PhantomCore.h"


#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

using namespace PhantomCore;
using test_support::TestVisual2DRenderer;

namespace
{
    int failureCount = 0;

    void Check(const bool condition, const std::string_view description)
    {
        if (!condition)
        {
            ++failureCount;
            std::cerr << "FAILED: " << description << '\n';
        }
    }

    // The Text packet data of packet; throws for another kind.
    [[nodiscard]] const TextPacket& TextOf(const DrawPacket& packet)
    {
        return std::get<TextPacket>(packet.content);
    }

    // The text content of a Text packet; null for another kind.
    [[nodiscard]] const TextContent* TextContentOf(const DrawPacket& packet) noexcept
    {
        const auto* text = std::get_if<TextPacket>(&packet.content);
        return text != nullptr ? text->text.get() : nullptr;
    }

    [[nodiscard]] bool NearlyEqual(
        const float first,
        const float second,
        const float epsilon = 1.0e-4F) noexcept
    {
        return std::abs(first - second) <= epsilon;
    }

    void TestManagedScreenVisual2D()
    {


        TestVisual2DRenderer renderer;
        ScreenVisual2DManager manager;
        manager.Initialize(renderer, {1280.0F, 720.0F});
        ScreenCanvasHandle canvasHandle = manager.CreateOwnedCanvas({
            {1280.0F, 720.0F},
            CanvasScaleMode::FixedHeight,
            {12.0F, 24.0F},
            3,
            false});
        const ScreenCanvasId canvasId = canvasHandle.Id();
        Visual2DCanvas* const canvas = canvasHandle.Get();
        Check(canvas != nullptr && manager.CanvasCount() == 1,
            "screen presentation manager owns created Canvas trees");
        if (canvas == nullptr)
        {
            return;
        }

        // The images end before the Shutdown below, so it finds no lease left.
        {
            const ImageLease first = manager.LeaseImage("images/test.png");
            const ImageLease duplicate = manager.LeaseImage(
                "IMAGES/folder/../TEST.PNG");
            Check(first.Get().value == duplicate.Get().value && renderer.imageLoads == 1 &&
                manager.ImageCount() == 1,
                "screen presentation manager caches normalized image paths");
            Check(NearlyEqual(manager.GetImageSize(first.Get()).value().width, 64.0F),
                "screen presentation manager exposes registered image metadata");
            const std::variant<ImageLease, std::string> missing = manager.TryLeaseImage("images/missing.png");
            Check(std::holds_alternative<std::string>(missing) && manager.ImageCount() == 1,
                "a file that does not load is a reason and registers nothing");
            bool missingThrows = false;
            try
            {
                static_cast<void>(manager.LeaseImage("images/missing.png"));
            }
            catch (const std::runtime_error&)
            {
                missingThrows = true;
            }
            Check(missingThrows && manager.ImageCount() == 1,
                "LeaseImage throws the reason of a file that does not load");

            // An alias answers every fit of its path without opening the file, while its lease lives.
            const ImageLease fallback = manager.LeaseImage("images/fallback.png");
            const int loadsBeforeAlias = renderer.imageLoads;
            ImageAliasLease alias = manager.LeaseAlias("images/missing.png", fallback);
            Check(static_cast<bool>(alias), "a path that is not registered takes an alias");
            {
                const std::variant<ImageLease, std::string> fitted = manager.TryLeaseImage("images/missing.png", {100, 100});
                const ImageLease* const aliased = std::get_if<ImageLease>(&fitted);
                Check(aliased != nullptr && aliased->Get().value == fallback.Get().value &&
                    renderer.imageLoads == loadsBeforeAlias,
                    "an aliased path returns its alias for a fit without opening the file");
                Check(manager.LeaseImage("IMAGES/MISSING.PNG").Get().value == fallback.Get().value,
                    "an aliased path returns its alias at its own size");
            }
            const ImageLease stepped = manager.LeaseImage("images/stepped.png", {100, 100});
            Check(!manager.LeaseAlias("images/stepped.png", fallback),
                "a path registered only at a fit step keeps its own image");
            Check(!manager.LeaseAlias("images/test.png", fallback),
                "a path registered at its own size keeps its own image");
            Check(!manager.LeaseAlias("images/missing.png", first),
                "an aliased path keeps its first alias");
            Check(static_cast<bool>(manager.LeaseAlias("images/stepped.png2", fallback)),
                "a path that only starts like a registered one takes an alias");
            alias.Reset();
            Check(std::holds_alternative<std::string>(manager.TryLeaseImage("images/missing.png", {100, 100})),
                "ending the alias lease forgets the alias");
        }

        RenderContext context;
        manager.Render(context);
        Check(renderer.screenSubmissions == 0,
            "hidden managed Canvas is not submitted");
        Check(canvasHandle.SetVisible(true),
            "managed Canvas visibility can be enabled");
        manager.Render(context);
        Check(renderer.screenSubmissions == 1 &&
            renderer.lastCanvas == canvas &&
            NearlyEqual(renderer.lastOrigin.x, 12.0F) &&
            renderer.lastZOrder == 3,
            "manager submits visible Canvas with its placement and Z-order");

        manager.OnResize(1920, 1080);
        Check(NearlyEqual(canvas->ViewportSize().width, 1920.0F) &&
            NearlyEqual(canvas->PixelScale(), 1.5F),
            "manager resizes owned Canvas trees with the Client viewport");
        ScreenCanvasHandle movedHandle = std::move(canvasHandle);
        Check(movedHandle.Get() == canvas && manager.CanvasCount() == 1,
            "moving a Canvas handle transfers ownership without removing it");
        canvasHandle.Reset();
        Check(!canvasHandle && movedHandle.Get() == canvas &&
            manager.CanvasCount() == 1,
            "resetting a moved-from handle preserves transferred Canvas ownership");
        movedHandle.Reset();
        Check(manager.CanvasCount() == 0 &&
            manager.FindCanvas(canvasId) == nullptr,
            "resetting an owned Canvas handle removes its presentation");
        {
            ScreenCanvasHandle automatic = manager.CreateOwnedCanvas();
            Check(automatic && manager.CanvasCount() == 1,
                "an owned Canvas remains registered for its handle lifetime");
        }
        Check(manager.CanvasCount() == 0,
            "destroying an owned Canvas handle removes its presentation");
        manager.Shutdown();
        Check(manager.ImageCount() == 0 && manager.LeasesLeftAtShutdown() == 0,
            "manager shutdown clears game-facing image registrations and finds no lease left");
    }

    [[nodiscard]] bool MatricesNearlyEqual(
        const Float4x4& first,
        const Float4x4& second,
        const float epsilon = 1.0e-4F) noexcept
    {
        for (std::size_t row = 0; row < 4; ++row)
            for (std::size_t column = 0; column < 4; ++column)
                if (!(std::abs(first.m[row][column] - second.m[row][column]) <= epsilon))
                    return false;
        return true;
    }

    void TestPublicMathTransforms()
    {
        const auto near = [](const Float3& a, const Float3& b)
        {
            return std::abs(a.x - b.x) < 1.0e-4F && std::abs(a.y - b.y) < 1.0e-4F &&
                   std::abs(a.z - b.z) < 1.0e-4F;
        };
        const Float3 point{1, 2, 3};
        Check(near(TransformPoint(point, IdentityMatrix()), point), "Identity preserves point coordinates");
        const auto transform = Multiply(ScalingMatrix(2, 3, 4), TranslationMatrix(5, -2, 7));
        const auto transformed = TransformPoint(point, transform);
        Check(near(transformed, {7, 4, 19}), "Row-vector composition applies scale before translation");
        Check(near(TransformDirection(point, transform), {2, 6, 12}), "Direction excludes translation");
        Check(near(TransformPoint(transformed, Inverse(transform)), point), "Inverse restores the original point");
        Check(near(TransformPoint({1, 0, 0}, RotationYMatrix(HalfPi)), {0, 0, -1}),
              "Positive Y rotation preserves the established handedness");
        const auto projection = OrthographicLHMatrix(4, 8, 2, 6);
        Check(near(TransformPoint({2, 4, 2}, projection), {1, 1, 0}) &&
              near(TransformPoint({-2, -4, 6}, projection), {-1, -1, 1}),
              "LH orthographic projection preserves clip-space bounds and depth");
    }

    // The lazy design (EngineOverview): setters only mark a derived value stale, and the first read makes it once.
    // Making it at each change instead would raise these counts, so this fails for an eager version.
    void TestLazyWorkIsDoneOnRead()
    {
        LazyValue<int> value;
        int fills = 0;
        const auto fill = [&fills](int& made) { made = ++fills; };
        Check(value.Made() == 0, "a new lazy value has not been made");
        for (int i = 0; i < 10; ++i)
            value.Invalidate();
        Check(value.Made() == 0, "invalidating does not make the value");
        static_cast<void>(value.Get(fill));
        static_cast<void>(value.Get(fill));
        Check(value.Made() == 1 && fills == 1, "ten invalidations and two reads make the value once");

        Camera camera;
        for (int i = 0; i < 10; ++i)
        {
            camera.SetPosition(static_cast<float>(i), 0.0F, 0.0F);
            camera.SetYawPitchRadians(0.1F * static_cast<float>(i), 0.0F);
            camera.SetPerspective(HalfPi, 1.0F + static_cast<float>(i), 0.5F, 100.0F);
        }
        Check(camera.ViewBuilds() == 0 && camera.ProjectionBuilds() == 0, "Camera setters make no matrix");
        static_cast<void>(camera.ViewProjectionMatrix());
        static_cast<void>(camera.ViewMatrix());
        static_cast<void>(camera.ProjectionMatrix());
        Check(camera.ViewBuilds() == 1 && camera.ProjectionBuilds() == 1,
              "thirty Camera changes and several reads make the view and the projection once");

        TransformNode parent;
        TransformNode first;
        TransformNode second;
        first.SetParent(&parent);
        second.SetParent(&parent);
        for (int i = 0; i < 10; ++i)
        {
            parent.SetPosition(static_cast<float>(i), 0.0F, 0.0F);
            parent.SetScale(1.0F + static_cast<float>(i), 1.0F, 1.0F);
        }
        Check(parent.WorldBuilds() == 0 && first.WorldBuilds() == 0 && second.WorldBuilds() == 0,
              "TransformNode setters make no world matrix, the children's included");
        static_cast<void>(first.WorldMatrix());
        Check(first.WorldBuilds() == 1 && parent.WorldBuilds() == 1 && second.WorldBuilds() == 0,
              "a read makes the world matrix of the node and its parents once, not its siblings'");
        static_cast<void>(first.WorldMatrix());
        Check(first.WorldBuilds() == 1, "a second read makes nothing");
        parent.SetPosition(99.0F, 0.0F, 0.0F);
        static_cast<void>(first.WorldMatrix());
        static_cast<void>(second.WorldMatrix());
        Check(first.WorldBuilds() == 2 && second.WorldBuilds() == 1 && parent.WorldBuilds() == 2,
              "a change of the parent makes each world matrix again on its next read, once");

        Visual2DCanvas canvas({240.0F, 140.0F}, CanvasScaleMode::Fixed);
        for (int i = 0; i < 20; ++i)
            canvas.Root().CreateChild("child").SetZIndex(20 - i);
        Check(canvas.Root().PaintOrderBuilds() == 0, "adding and re-ordering children does not make the paint order");
        static_cast<void>(canvas.BuildDrawList());
        static_cast<void>(canvas.BuildDrawList());
        Check(canvas.Root().PaintOrderBuilds() == 1, "twenty added children and two draws make the paint order once");

        auto& label = CreateLabel(canvas.Root(), {0, 0, 120, 32}, L"Lazy");
        auto& text = *label.GetComponent<TextVisualComponent>();
        for (int i = 0; i < 5; ++i)
        {
            text.SetText(std::to_wstring(i));
            text.SetFontSize(12.0F + static_cast<float>(i));
        }
        Check(text.ContentBuilds() == 0, "TextVisualComponent setters make no content");
        static_cast<void>(canvas.BuildDrawList());
        static_cast<void>(canvas.BuildDrawList());
        Check(text.ContentBuilds() == 1, "ten text changes and two draws make the content once");
        text.SetText(L"Again");
        static_cast<void>(canvas.BuildDrawList());
        Check(text.ContentBuilds() == 2, "a change after a draw makes the content again on the next draw");
    }

    // A derived value is made once until its owner says that what it derives from changed, and a container keeps its
    // storage when it is made again.
    void TestLazyValue()
    {
        LazyValue<std::vector<int>> value;
        const LazyValue<std::vector<int>>& readOnly = value;
        int fills = 0;
        const auto fill = [&fills](std::vector<int>& values)
        {
            ++fills;
            values.assign(3, fills);
        };
        Check(readOnly.IsStale(), "a new lazy value is stale");
        const std::vector<int>& first = readOnly.Get(fill);
        Check(fills == 1 && first.size() == 3 && first.front() == 1 && !readOnly.IsStale(),
              "the first read makes the value");
        static_cast<void>(readOnly.Get(fill));
        Check(fills == 1, "a read of a fresh value does not make it again");
        value.Invalidate();
        Check(readOnly.IsStale(), "Invalidate makes the value stale");
        const std::vector<int>& second = readOnly.Get(fill);
        Check(fills == 2 && second.front() == 2 && &second == &first && second.data() == first.data(),
              "a stale value is made again in place");
        for (int i = 0; i < 100000; ++i)
        {
            value.Invalidate();
            static_cast<void>(value.Get(fill));
        }
        Check(fills == 100002 && value.Get(fill).front() == 100002 && !value.IsStale(),
              "a hundred thousand invalidations make the value each time and leave it fresh");
    }

    void TestCameraMatrices()
    {

        Camera camera;
        const Camera& readOnlyCamera = camera;
        const Float4x4 initialView = readOnlyCamera.ViewMatrix();
        const Float4x4 initialProjection = readOnlyCamera.ProjectionMatrix();
        Check(
            MatricesNearlyEqual(
                readOnlyCamera.ViewProjectionMatrix(),
                Multiply(initialView, initialProjection)),
            "a const Camera returns its cached view-projection matrix");

        camera.SetPosition(2.0F, 3.0F, -4.0F);
        camera.SetYawPitchRadians(QuarterPi, -0.2F);
        const Float4x4 movedView = readOnlyCamera.ViewMatrix();
        Check(
            !MatricesNearlyEqual(movedView, initialView),
            "camera movement invalidates the cached view matrix");
        Check(
            MatricesNearlyEqual(
                readOnlyCamera.ProjectionMatrix(),
                initialProjection),
            "camera movement preserves the cached projection matrix");
        Check(
            MatricesNearlyEqual(
                readOnlyCamera.ViewProjectionMatrix(),
                Multiply(movedView, initialProjection)),
            "camera movement refreshes the cached view-projection matrix");

        camera.SetPerspective(HalfPi, 16.0F / 9.0F, 0.5F, 500.0F);
        const Float4x4 perspectiveProjection = readOnlyCamera.ProjectionMatrix();
        Check(
            MatricesNearlyEqual(readOnlyCamera.ViewMatrix(), movedView),
            "projection changes preserve the cached view matrix");
        Check(
            !MatricesNearlyEqual(perspectiveProjection, initialProjection),
            "perspective changes invalidate the cached projection matrix");
        Check(
            MatricesNearlyEqual(
                readOnlyCamera.ViewProjectionMatrix(),
                Multiply(movedView, perspectiveProjection)),
            "perspective changes refresh the cached view-projection matrix");

        camera.SetOrthographic(1920.0F, 1080.0F, 0.0F, 10.0F);
        const Float4x4 orthographicProjection =
            OrthographicLHMatrix(1920.0F, 1080.0F, 0.0F, 10.0F);
        Check(
            MatricesNearlyEqual(
                readOnlyCamera.ProjectionMatrix(),
                orthographicProjection),
            "orthographic mode refreshes the cached projection matrix");
        Check(
            MatricesNearlyEqual(
                readOnlyCamera.ViewProjectionMatrix(),
                Multiply(movedView, orthographicProjection)),
            "orthographic mode refreshes the cached view-projection matrix");
    }

    void TestPerspectiveFrustum()
    {


        Camera camera;
        camera.SetPerspective(HalfPi, 1.0F, 1.0F, 10.0F);
        const ViewFrustum& frustum = camera.Frustum();

        Check(
            Classify(frustum, Sphere3D{{0.0F, 0.0F, 5.0F}, 0.5F}) ==
                VolumeIntersection::Inside,
            "perspective frustum contains a sphere in front of the camera");
        Check(
            Classify(frustum, Sphere3D{{0.0F, 0.0F, -2.0F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "perspective frustum rejects a sphere behind the camera");
        Check(
            Classify(frustum, Sphere3D{{-6.0F, 0.0F, 5.0F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "perspective frustum rejects a sphere beyond the left plane");
        Check(
            Classify(frustum, Sphere3D{{6.0F, 0.0F, 5.0F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "perspective frustum rejects a sphere beyond the right plane");
        Check(
            Classify(frustum, Sphere3D{{0.0F, 6.0F, 5.0F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "perspective frustum rejects a sphere beyond the top plane");
        Check(
            Classify(frustum, Sphere3D{{0.0F, -6.0F, 5.0F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "perspective frustum rejects a sphere beyond the bottom plane");
        Check(
            Classify(frustum, Sphere3D{{0.0F, 0.0F, 0.25F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "perspective frustum rejects a sphere before the near plane");
        Check(
            Classify(frustum, Sphere3D{{0.0F, 0.0F, 11.0F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "perspective frustum rejects a sphere beyond the far plane");
        Check(
            Classify(frustum, Sphere3D{{5.2F, 0.0F, 5.0F}, 0.5F}) ==
                VolumeIntersection::Intersecting,
            "perspective frustum reports a sphere crossing a side plane");
        Check(
            Classify(frustum, Sphere3D{{0.0F, 0.0F, 0.75F}, 0.5F}) ==
                VolumeIntersection::Intersecting,
            "perspective frustum reports a sphere crossing the near plane");
    }

    void TestOrthographicFrustum()
    {


        Camera camera;
        camera.SetOrthographic(8.0F, 6.0F, 1.0F, 10.0F);
        const ViewFrustum& frustum = camera.Frustum();

        Check(
            Classify(frustum, Sphere3D{{0.0F, 0.0F, 5.0F}, 0.5F}) ==
                VolumeIntersection::Inside,
            "orthographic frustum contains a centered sphere");
        Check(
            Classify(frustum, Sphere3D{{-4.5F, 0.0F, 5.0F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "orthographic frustum rejects a sphere beyond the left plane");
        Check(
            Classify(frustum, Sphere3D{{4.5F, 0.0F, 5.0F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "orthographic frustum rejects a sphere beyond the right plane");
        Check(
            Classify(frustum, Sphere3D{{0.0F, 3.5F, 5.0F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "orthographic frustum rejects a sphere beyond the top plane");
        Check(
            Classify(frustum, Sphere3D{{0.0F, -3.5F, 5.0F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "orthographic frustum rejects a sphere beyond the bottom plane");
        Check(
            Classify(frustum, Sphere3D{{0.0F, 0.0F, 0.25F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "orthographic frustum rejects a sphere before the near plane");
        Check(
            Classify(frustum, Sphere3D{{0.0F, 0.0F, 11.0F}, 0.25F}) ==
                VolumeIntersection::Outside,
            "orthographic frustum rejects a sphere beyond the far plane");
        Check(
            Classify(frustum, Sphere3D{{4.2F, 0.0F, 5.0F}, 0.5F}) ==
                VolumeIntersection::Intersecting,
            "orthographic frustum reports a sphere crossing a side plane");

        const Sphere3D projectionProbe{{3.0F, 0.0F, 5.0F}, 0.25F};
        Check(
            Classify(frustum, projectionProbe) == VolumeIntersection::Inside,
            "orthographic probe starts inside the cached frustum");
        camera.SetOrthographicSize(4.0F, 6.0F);
        Check(
            Classify(camera.Frustum(), projectionProbe) ==
                VolumeIntersection::Outside,
            "projection changes refresh the cached camera frustum");
    }

    // World matrices follow every setter and relink: a chain 500 deep and a parent with 2,000 children, moved and
    // relinked many times, then destroyed (children first, and the parent first).
    void TestTransformHierarchyUpkeep()
    {
        constexpr int ChainLength = 500;
        constexpr int ChildCount = 2000;
        {
            std::vector<std::unique_ptr<TransformNode>> chain;
            for (int i = 0; i < ChainLength; ++i)
            {
                chain.push_back(std::make_unique<TransformNode>());
                chain.back()->SetPosition(1.0F, 0.0F, 0.0F);
                if (i > 0)
                    chain.back()->SetParent(chain[static_cast<std::size_t>(i - 1)].get());
            }
            Check(NearlyEqual(chain.back()->WorldMatrix().m[3][0], static_cast<float>(ChainLength)),
                  "a chain of 500 nodes adds up its offsets");
            for (int i = 0; i < 200; ++i)
                chain.front()->SetPosition(static_cast<float>(i), 0.0F, 0.0F);
            Check(NearlyEqual(chain.back()->WorldMatrix().m[3][0], static_cast<float>(ChainLength - 1 + 199)),
                  "a change at the root reaches the end of the chain");
            chain[ChainLength / 2]->SetParent(nullptr);
            Check(NearlyEqual(chain.back()->WorldMatrix().m[3][0], static_cast<float>(ChainLength - ChainLength / 2)),
                  "cutting the chain in the middle restarts the lower half's world matrices");
            // The root goes first: the nodes below it are unlinked and keep their own world matrices.
            chain.front().reset();
            Check(NearlyEqual(chain[1]->WorldMatrix().m[3][0], 1.0F), "a node whose parent was destroyed stands alone");
        }
        TransformNode parent;
        std::vector<std::unique_ptr<TransformNode>> children;
        for (int i = 0; i < ChildCount; ++i)
        {
            children.push_back(std::make_unique<TransformNode>());
            children.back()->SetPosition(static_cast<float>(i), 0.0F, 0.0F);
            children.back()->SetParent(&parent);
        }
        for (int step = 1; step <= 100; ++step)
            parent.SetPosition(0.0F, static_cast<float>(step), 0.0F);
        bool followed = true;
        for (int i = 0; i < ChildCount; ++i)
        {
            const Float4x4& world = children[static_cast<std::size_t>(i)]->WorldMatrix();
            followed = followed && NearlyEqual(world.m[3][0], static_cast<float>(i)) && NearlyEqual(world.m[3][1], 100.0F);
        }
        Check(followed, "2,000 children follow a parent moved 100 times");
        children.clear();
        Check(parent.Children().empty(), "destroyed children leave their parent");
    }

    void TestFrustumAndWorldBoundsUpdates()
    {


        Camera camera;
        camera.SetOrthographic(10.0F, 10.0F, 1.0F, 20.0F);
        const Sphere3D localSphere{{0.0F, 0.0F, 0.0F}, 1.0F};

        TransformNode parent;
        parent.SetPosition(3.0F, 2.0F, 5.0F);
        parent.SetScale(2.0F, 3.0F, 4.0F);

        TransformNode instanceTransform;
        instanceTransform.SetParent(&parent);
        instanceTransform.SetPosition(1.0F, 0.0F, 0.0F);
        instanceTransform.SetRotationRollPitchYaw(
            0.0F,
            QuarterPi,
            0.0F);

        const std::optional<Sphere3D> placedInitialSphere = TransformSphere(
            localSphere,
            instanceTransform.WorldMatrix());
        Check(placedInitialSphere.has_value(), "a finite transform places the sphere in the world");
        const Sphere3D initialWorldSphere = placedInitialSphere.value_or(Sphere3D{});
        Check(
            NearlyEqual(initialWorldSphere.center.x, 5.0F) &&
                NearlyEqual(initialWorldSphere.center.y, 2.0F) &&
                NearlyEqual(initialWorldSphere.center.z, 5.0F),
            "world sphere center follows the parent transform");
        Check(
            initialWorldSphere.radius >= 4.0F,
            "world sphere conservatively covers rotation and nonuniform scale");
        Check(
            Classify(camera.Frustum(), initialWorldSphere) !=
                VolumeIntersection::Outside,
            "transformed instance bounds remain visible when crossing a plane");

        parent.SetPosition(20.0F, 2.0F, 5.0F);
        const Sphere3D movedWorldSphere = TransformSphere(
            localSphere,
            instanceTransform.WorldMatrix()).value_or(Sphere3D{});
        Check(
            movedWorldSphere.center.x > initialWorldSphere.center.x + 10.0F,
            "world sphere refreshes after its parent moves");
        Check(
            Classify(camera.Frustum(), movedWorldSphere) ==
                VolumeIntersection::Outside,
            "moved instance bounds leave the cached camera frustum");

        camera.SetPosition(20.0F, 0.0F, 0.0F);
        Check(
            Classify(camera.Frustum(), movedWorldSphere) !=
                VolumeIntersection::Outside,
            "camera movement refreshes the frustum around moved bounds");

        Float4x4 rotatedNonuniformWorld{};
        rotatedNonuniformWorld = Multiply(
            ScalingMatrix(-2.0F, 3.0F, 4.0F), RotationYMatrix(QuarterPi));
        const Sphere3D rotatedWorldSphere = TransformSphere(
            Sphere3D{{1.0F, 0.0F, 0.0F}, 2.0F},
            rotatedNonuniformWorld).value_or(Sphere3D{});
        Check(
            NearlyEqual(rotatedWorldSphere.radius, 8.0F),
            "rotated sphere radius uses the largest absolute axis scale");
    }

    void TestPlaneAndLines()
    {


        const Plane3D ground{{0.0F, 2.0F, 0.0F}, 0.0F};
        const Line3D descending{{0.0F, 2.0F, 0.0F}, {0.0F, -2.0F, 0.0F}};
        const auto lineHit = Intersect(ground, descending);
        Check(lineHit.has_value(), "plane intersects an infinite line");
        if (lineHit)
        {
            Check(NearlyEqual(lineHit->parameter, 1.0F), "line parameter");
            Check(NearlyEqual(lineHit->point.y, 0.0F), "line hit position");
            Check(NearlyEqual(lineHit->normal.y, 1.0F), "plane normal normalized");
        }

        Check(
            !Intersects(
                ground,
                Line3D{{0.0F, 2.0F, 0.0F}, {1.0F, 0.0F, 0.0F}}),
            "separate parallel line does not intersect plane");
        Check(
            Intersects(
                ground,
                Line3D{{0.0F, 0.0F, 0.0F}, {1.0F, 0.0F, 0.0F}}),
            "coplanar line intersects plane");
        Check(
            !Intersects(
                ground,
                Ray3D{{0.0F, 1.0F, 0.0F}, {0.0F, 1.0F, 0.0F}}),
            "ray pointing away from plane does not intersect");

        const auto segmentHit = Intersect(
            ground,
            LineSegment3D{{0.0F, -1.0F, 0.0F}, {0.0F, 1.0F, 0.0F}});
        Check(segmentHit.has_value(), "plane intersects finite segment");
        if (segmentHit)
        {
            Check(
                NearlyEqual(segmentHit->parameter, 0.5F),
                "segment parameter is normalized");
        }
        Check(
            Intersects(
                ground,
                LineSegment3D{{1.0F, 0.0F, 1.0F}, {1.0F, 0.0F, 1.0F}}),
            "degenerate segment on plane is a point intersection");
    }

    void TestTwoDimensionalQueries()
    {


        const Circle2D circle{{0.0F, 1.0F}, 1.0F};
        Check(
            Intersects(circle, Line2D{{0.0F, 0.0F}, {2.0F, 0.0F}}),
            "circle tangent to infinite line");
        Check(
            !Intersects(circle, Line2D{{0.0F, -1.0F}, {1.0F, 0.0F}}),
            "circle separate from infinite line");
        Check(
            Intersects(
                circle,
                LineSegment2D{{-2.0F, 0.0F}, {2.0F, 0.0F}}),
            "circle tangent to segment");
        Check(
            !Intersects(
                circle,
                LineSegment2D{{2.0F, 0.0F}, {3.0F, 0.0F}}),
            "circle does not reach finite segment");

        const Obb2D rotatedBox{
            {0.0F, 0.0F},
            {2.0F, 0.5F},
            QuarterPi};
        Check(
            Intersects(Circle2D{{1.2F, 1.2F}, 0.25F}, rotatedBox),
            "circle intersects rotated OBB");
        Check(
            !Intersects(Circle2D{{4.0F, 4.0F}, 0.5F}, rotatedBox),
            "circle is separate from rotated OBB");

        const Obb2D overlapping{
            {1.0F, 0.0F},
            {1.0F, 1.0F},
            -QuarterPi};
        const Obb2D separate{
            {6.0F, 0.0F},
            {1.0F, 1.0F},
            QuarterPi};
        Check(Intersects(rotatedBox, overlapping), "two OBBs overlap");
        Check(!Intersects(rotatedBox, separate), "two OBBs are separate");

        const Float2 closest = ClosestPoint(
            Obb2D{{0.0F, 0.0F}, {1.0F, 2.0F}, 0.0F},
            {4.0F, 3.0F});
        Check(
            NearlyEqual(closest.x, 1.0F) && NearlyEqual(closest.y, 2.0F),
            "closest point on 2D OBB");

        Check(
            !Intersects(
                Circle2D{{0.0F, 0.0F}, -1.0F},
                Line2D{{}, {1.0F, 0.0F}}),
            "negative circle radius is rejected");
        Check(
            !Intersects(
                Circle2D{{0.0F, 0.0F}, 1.0F},
                Line2D{{}, {0.0F, 0.0F}}),
            "zero line direction is rejected");
    }

    void TestThreeDimensionalVolumes()
    {


        const Obb3D first{
            {0.0F, 0.0F, 0.0F},
            {1.0F, 1.0F, 1.0F},
            {0.0F, 0.0F, 0.0F, 1.0F}};
        const float halfAngle = QuarterPi * 0.5F;
        const Obb3D rotated{
            {1.4F, 0.0F, 0.0F},
            {1.0F, 0.5F, 1.0F},
            {0.0F, std::sin(halfAngle), 0.0F, std::cos(halfAngle)}};
        const Obb3D separate{
            {5.0F, 0.0F, 0.0F},
            {1.0F, 1.0F, 1.0F},
            {0.0F, 0.0F, 0.0F, 1.0F}};

        Check(Intersects(first, rotated), "two 3D OBBs overlap");
        Check(!Intersects(first, separate), "two 3D OBBs are separate");

        const Sphere3D sphere{{0.0F, 0.0F, 0.0F}, 1.0F};
        Check(
            Intersects(
                sphere,
                Line3D{{-2.0F, 1.0F, 0.0F}, {1.0F, 0.0F, 0.0F}}),
            "sphere tangent to infinite line");
        Check(
            !Intersects(
                sphere,
                Ray3D{{2.0F, 0.0F, 0.0F}, {1.0F, 0.0F, 0.0F}}),
            "ray points away from sphere");
        Check(
            Intersects(
                sphere,
                LineSegment3D{{-2.0F, 0.0F, 0.0F}, {2.0F, 0.0F, 0.0F}}),
            "sphere intersects finite segment");
        Check(Intersects(sphere, first), "sphere intersects 3D OBB");
        Check(
            !Intersects(Sphere3D{{4.0F, 4.0F, 4.0F}, 0.5F}, first),
            "sphere is separate from 3D OBB");
    }

    void TestTriangleAndUvSurfaces()
    {


        const Triangle3D triangle{
            {-1.0F, -1.0F, 0.0F},
            {-1.0F, 1.0F, 0.0F},
            {1.0F, 1.0F, 0.0F}};
        const Ray3D centerRay{{0.0F, 0.0F, -2.0F}, {0.0F, 0.0F, 1.0F}};
        const auto triangleHit = Intersect(triangle, centerRay);
        Check(triangleHit.has_value(), "ray intersects an indexed UI triangle");
        if (triangleHit)
        {
            const float weightSum = triangleHit->barycentric.x +
                triangleHit->barycentric.y + triangleHit->barycentric.z;
            Check(NearlyEqual(weightSum, 1.0F), "triangle barycentric weights");
            Check(NearlyEqual(triangleHit->parameter, 2.0F), "triangle ray parameter");
        }

        Float4x4 identity{};
        identity = IdentityMatrix();
        const PlaneVisual2DSurface plane(
            2.0F, 2.0F, identity);
        const auto planeHit = plane.Raycast(centerRay);
        Check(planeHit.has_value(), "world-space UI plane is raycastable");
        if (planeHit)
        {
            Check(
                NearlyEqual(planeHit->uv.x, 0.5F) &&
                    NearlyEqual(planeHit->uv.y, 0.5F),
                "plane center maps to center UV");
        }
        WorldSpaceVisual2DCanvas worldCanvas(
            {200.0F, 100.0F},
            std::make_unique<PlaneVisual2DSurface>(
                2.0F, 2.0F, identity));
        const auto upperCanvasPoint = worldCanvas.MapPointer(
            Ray3D{{0.0F, 0.5F, -2.0F}, {0.0F, 0.0F, 1.0F}});
        Check(
            upperCanvasPoint.has_value() &&
                NearlyEqual(upperCanvasPoint->x, 0.0F) &&
                NearlyEqual(upperCanvasPoint->y, 25.0F),
            "world surface input maps to centered Y-up Canvas coordinates");

        const RectangleShape rectangle(2.0F, 2.0F);
        const MeshUvVisual2DSurface mesh(rectangle, identity);
        const auto meshHit = mesh.Raycast(centerRay);
        Check(meshHit.has_value(), "mesh UV UI surface is raycastable");
        if (meshHit)
        {
            Check(
                NearlyEqual(meshHit->uv.x, 0.5F) &&
                    NearlyEqual(meshHit->uv.y, 0.5F),
                "barycentric interpolation preserves rectangle UV");
        }

        const CurvedRectangleShape curvedRectangle(
            3.2F,
            2.1F,
            QuarterPi,
            32);
        Check(
            curvedRectangle.VertexCount() == 66 &&
                curvedRectangle.IndexCount() == 192,
            "curved rectangle creates a segmented indexed strip");
        const MeshUvVisual2DSurface curvedMesh(
            curvedRectangle, identity);
        const auto curvedHit = curvedMesh.Raycast(centerRay);
        Check(curvedHit.has_value(), "curved UI surface is raycastable");
        if (curvedHit)
        {
            Check(
                NearlyEqual(curvedHit->uv.x, 0.5F) &&
                    NearlyEqual(curvedHit->uv.y, 0.5F),
                "curved surface center maps to center Canvas UV");
        }
        const auto curvedRightHit = curvedMesh.Raycast(
            Ray3D{{1.0F, 0.0F, -2.0F}, {0.0F, 0.0F, 1.0F}});
        Check(
            curvedRightHit.has_value() &&
                curvedRightHit->uv.x > 0.75F &&
                curvedRightHit->uv.x < 0.9F,
            "curved-surface BVH reaches a noncentral triangle group");
        const auto curvedMiss = curvedMesh.Raycast(
            Ray3D{{0.0F, 2.0F, -2.0F}, {0.0F, 0.0F, 1.0F}});
        Check(
            !curvedMiss.has_value(),
            "curved-surface BVH rejects a ray outside its root bounds");
    }

    void TestMeshUvNearestTriangle()
    {
        class LayeredShape final : public Shape
        {
        public:
            LayeredShape()
            {
                // The farther triangle is visited first from the front.
                SetMeshData({
                    {{-1.0F, -1.0F, 1.0F}, {0.0F, 0.0F}},
                    {{0.0F, 1.0F, 1.0F}, {1.0F, 0.0F}},
                    {{1.0F, -1.0F, 1.0F}, {1.0F, 1.0F}},
                    {{-1.0F, -1.0F, 0.0F}, {0.0F, 0.0F}},
                    {{0.0F, 1.0F, 0.0F}, {0.0F, 1.0F}},
                    {{1.0F, -1.0F, 0.0F}, {1.0F, 0.0F}}},
                    {0, 1, 2, 3, 4, 5});
            }
        };

        Float4x4 identity{};
        identity = IdentityMatrix();
        const LayeredShape shape;
        const MeshUvVisual2DSurface surface(shape, identity, true);
        const auto front = surface.Raycast(
            Ray3D{{0.0F, 0.0F, -2.0F}, {0.0F, 0.0F, 1.0F}});
        Check(front.has_value() &&
            NearlyEqual(front->rayParameter, 2.0F) &&
            NearlyEqual(front->worldPosition.z, 0.0F) &&
            NearlyEqual(front->uv.x, 0.25F) && NearlyEqual(front->uv.y, 0.5F),
            "a closer triangle replaces both the ray hit and its interpolated UV");
        const auto back = surface.Raycast(
            Ray3D{{0.0F, 0.0F, 3.0F}, {0.0F, 0.0F, -1.0F}});
        Check(back.has_value() &&
            NearlyEqual(back->rayParameter, 2.0F) &&
            NearlyEqual(back->worldPosition.z, 1.0F) &&
            NearlyEqual(back->uv.x, 0.75F) && NearlyEqual(back->uv.y, 0.25F),
            "a farther triangle cannot replace the nearest hit or its UV");
        Check(!surface.Raycast(
            Ray3D{{0.9F, 0.9F, -2.0F}, {0.0F, 0.0F, 1.0F}}).has_value(),
            "a ray inside the BVH bounds can miss every triangle");
    }

    void TestCustomColliderExceptions()
    {
        static_assert(!noexcept(std::declval<Visual2DComponent&>().HitTest(Point{})));
        static_assert(noexcept(std::declval<RectangleCollider2DComponent&>().HitTest(Point{})));
        static_assert(noexcept(std::declval<CircleCollider2DComponent&>().HitTest(Point{})));
        Visual2DCanvas canvas;
        auto& node = canvas.Root().CreateChild("throwing custom collider");
        node.SetBounds({-10, -10, 20, 20});
        int calls{};
        auto& collider = node.AddComponent<CustomCollider2DComponent>(
            [&](const Visual2DNode&, Point) -> bool
            {
                ++calls;
                throw std::runtime_error("custom hit-test failure");
            });
        node.AddComponent<PointerReceiverComponent>();
        Visual2DInputRouter router;
        const PointerInput input{{0, 0}, true, false, false, false, 0.0F, 1};
        bool caught{};
        try { router.Process(canvas, input); }
        catch (const std::runtime_error& error)
        { caught = std::string_view(error.what()) == "custom hit-test failure"; }
        Check(caught && calls == 1 && !router.HoveredNode().has_value() && !router.CapturedNode().has_value(),
            "CustomCollider exceptions propagate through the component, node, Canvas and router");
        collider.SetHandler([&](const Visual2DNode&, Point)
        {
            ++calls;
            return true;
        });
        router.Process(canvas, input);
        Check(calls == 2 && router.HoveredNode() == node.Id(),
            "a failed hit test leaves the cache dirty so the same pointer snapshot can retry");
        router.Process(canvas, input);
        Check(calls == 2, "a successful retry restores stationary-pointer cache reuse");
    }

    // A Leave handler removes the node the pointer moved onto. Outside Canvas
    // Update the node is destroyed at once, so the router must not enter or
    // press it afterwards.
    void TestRouterNodeRemovedByHandler()
    {
        Visual2DCanvas canvas;
        auto& left = canvas.Root().CreateChild("left");
        left.SetBounds({-40, -10, 20, 20});
        left.AddComponent<RectangleCollider2DComponent>();
        auto& right = canvas.Root().CreateChild("right");
        right.SetBounds({20, -10, 20, 20});
        right.AddComponent<RectangleCollider2DComponent>();
        const NodeId rightId = right.Id();
        int rightEvents{};
        right.AddComponent<PointerReceiverComponent>(
            [&rightEvents](Visual2DNode&, const PointerEvent&, std::vector<Action>&) { ++rightEvents; });
        left.AddComponent<PointerReceiverComponent>(
            [&canvas, rightId](Visual2DNode&, const PointerEvent& event, std::vector<Action>&)
            {
                if (event.Type() == PointerEventType::Leave)
                    static_cast<void>(canvas.RemoveNode(rightId));
            });

        Visual2DInputRouter router;
        router.Process(canvas, {{-30, 0}, true, false, false, false, 0.0F, 1});
        Check(router.HoveredNode() == left.Id(), "the pointer hovers the left node first");
        router.Process(canvas, {{30, 0}, true, true, true, false, 0.0F, 2});
        Check(canvas.FindNode(rightId) == nullptr && rightEvents == 0,
            "a node removed by a Leave handler receives no Enter, Press or Move");
        Check(!router.HoveredNode().has_value() && !router.CapturedNode().has_value(),
            "a node removed by a Leave handler is neither hovered nor captured");
        router.Process(canvas, {{30, 0}, true, false, false, true, 0.0F, 3});
        Check(!router.CapturedNode().has_value(), "releasing over the removed node changes nothing");
    }

    void TestVisual2DRouting()
    {
        Visual2DCanvas canvas(
            {320.0F, 180.0F},
            CanvasScaleMode::Fixed);
        const auto canvasPoint = [](const float x, const float y)
        {
            return Point{x - 160.0F, 90.0F - y};
        };
        const auto topLeftRect = [](
            const float x,
            const float y,
            const float width,
            const float height)
        {
            return Rect{x, -y - height, width, height};
        };
        auto& button = CreateButton(
            canvas.AnchorNode(Anchor::TopLeft),
            topLeftRect(20.0F, 20.0F, 120.0F, 40.0F),
            L"Apply");

        Visual2DInputRouter router;
        router.Process(
            canvas,
            {canvasPoint(40.0F, 35.0F),
                true, true, true, false, 0.0F, 10});
        Check(button.IsPressed(), "UI button captures a pointer press");
        router.Process(
            canvas,
            {canvasPoint(40.0F, 35.0F),
                true, false, false, true, 0.0F, 20});
        const std::vector<Action> actions = canvas.TakeActions();
        Check(!button.IsPressed(), "UI button releases pointer capture");
        Check(
            actions.size() == 1 &&
                actions[0].Type() == ActionType::Clicked &&
                actions[0].source == button.Id(),
            "press and release on one button emits a click");

        auto& slider = CreateSlider(
            canvas.AnchorNode(Anchor::TopLeft),
            topLeftRect(20.0F, 80.0F, 200.0F, 40.0F),
            SliderRange{},
            0.0F);
        auto* sliderBehavior = slider.GetComponent<
            SliderComponent>();
        router.Process(
            canvas,
            {canvasPoint(30.0F, 100.0F),
                true, true, true, false, 0.0F, 30});
        router.Process(
            canvas,
            {canvasPoint(300.0F, 100.0F),
                true, true, false, false, 0.0F, 40});
        Check(
            sliderBehavior != nullptr &&
                NearlyEqual(sliderBehavior->Value(), 1.0F),
            "captured slider keeps receiving movement outside its bounds");
        router.Process(
            canvas,
            {canvasPoint(300.0F, 100.0F),
                true, false, false, true, 0.0F, 50});

        (void)CreateSprite(
            canvas.AnchorNode(Anchor::TopLeft),
            topLeftRect(240.0F, 20.0F, 40.0F, 40.0F),
            ImageHandle{123});
        const std::vector<DrawPacket> imageCommands =
            canvas.BuildDrawList();
        const bool imageCommandFound = std::any_of(
            imageCommands.begin(),
            imageCommands.end(),
            [](const DrawPacket& command)
            {
                const auto* image = std::get_if<ImagePacket>(&command.content);
                return image != nullptr && image->image.value == 123;
            });
        Check(
            imageCommandFound,
            "UI image widgets emit reusable image draw commands");

        auto& pointerProbe = canvas.CreateNode(
            Anchor::TopLeft,
            "StationaryPointerProbe");
        pointerProbe.SetBounds({240.0F, -130.0F, 60.0F, 30.0F});
        std::size_t hitTestCount{};
        pointerProbe.AddComponent<
            CustomCollider2DComponent>(
            [&hitTestCount](
                const Visual2DNode&,
                const Point localPosition)
            {
                ++hitTestCount;
                const Rect bounds{
                    0.0F, 0.0F, 60.0F, 30.0F};
                return bounds.Contains(localPosition);
            });
        std::size_t moveEventCount{};
        pointerProbe.AddComponent<
            PointerReceiverComponent>(
            [&moveEventCount](
                Visual2DNode&,
                const PointerEvent& event,
                std::vector<Action>&)
            {
                if (event.Type() == PointerEventType::Move)
                {
                    ++moveEventCount;
                }
            });

        Visual2DInputRouter cachedRouter;
        const PointerInput stationaryPointer{
            canvasPoint(260.0F, 145.0F),
            true, false, false, false, 0.0F, 60};
        cachedRouter.Process(canvas, stationaryPointer);
        cachedRouter.Process(canvas, stationaryPointer);
        Check(
            hitTestCount == 1 && moveEventCount == 1,
            "stationary pointer snapshots skip hit tests and UI moves");
        cachedRouter.InvalidateHitTest();
        cachedRouter.Process(canvas, stationaryPointer);
        Check(
            hitTestCount == 2 && moveEventCount == 2,
            "invalidated UI geometry refreshes a stationary pointer hit");

        DropdownStyle dropdownStyle;
        dropdownStyle.list.rowHeight = 20.0F;
        dropdownStyle.list.visibleRows = 3.0F;
        auto& combo = CreateDropdown(
            canvas.AnchorNode(Anchor::TopLeft),
            topLeftRect(20.0F, 130.0F, 180.0F, 30.0F),
            {L"Driver 0", L"Driver 1", L"Driver 2", L"Driver 3", L"Driver 4"},
            dropdownStyle);
        auto* comboBehavior = combo.GetComponent<DropdownComponent>();

        // A click on the box opens its list in the overlay layer, above the rest of the Canvas.
        router.Process(
            canvas,
            {canvasPoint(50.0F, 145.0F),
                true, true, true, false, 0.0F, 60});
        router.Process(
            canvas,
            {canvasPoint(50.0F, 145.0F),
                true, false, false, true, 0.0F, 70});
        Check(
            comboBehavior->IsOpen() && comboBehavior->List() != nullptr,
            "drop-down opens its list from the box click");

        // Moving the pointer elsewhere keeps the list open; only a press or wheel turn outside closes it.
        router.Process(
            canvas,
            {canvasPoint(300.0F, 20.0F),
                true, false, false, false, 0.0F, 75});
        Check(
            comboBehavior->IsOpen(),
            "drop-down list stays open after the pointer leaves it");

        // One wheel tick over the list scrolls it one row; a click then chooses the row under the pointer.
        const Rect list = comboBehavior->List()->BoundsInCanvas();
        const Point inList{list.x + list.width * 0.5F, list.y + list.height - 4.0F - 10.0F};
        router.Process(canvas, {inList, true, false, false, false, -1.0F, 80});
        canvas.Update(0.0);
        router.InvalidateHitTest();
        router.Process(canvas, {inList, true, true, true, false, 0.0F, 90});
        router.Process(canvas, {inList, true, false, false, true, 0.0F, 100});
        const std::vector<Action> comboActions = canvas.TakeActions();
        Check(
            comboBehavior->SelectedIndex() == 1 && !comboBehavior->IsOpen() && !comboActions.empty() &&
                comboActions.back().Type() == ActionType::SelectionChanged &&
                comboActions.back().source == combo.Id(),
            "drop-down wheel scrolling chooses the shifted row and closes the list");
    }

    void TestVisual2DClipping()
    {
        Visual2DCanvas canvas(
            {200.0F, 100.0F},
            CanvasScaleMode::Fixed);
        auto& viewport = canvas.CreateNode(
            Anchor::Center,
            "Viewport");
        viewport.SetPivot({0.0F, 0.0F});
        viewport.SetBounds({-40.0F, -20.0F, 80.0F, 40.0F});
        viewport.SetClipRect({0.0F, 0.0F, 80.0F, 40.0F});
        auto& child = CreateButton(
            viewport,
            {60.0F, 0.0F, 40.0F, 40.0F},
            L"Clipped");
        child.GetComponent<SpriteVisualComponent>()->
            SetCornerRadius(6.0F);

        const std::vector<DrawPacket> packets =
            canvas.BuildDrawList();
        Check(
            !packets.empty() && std::ranges::all_of(
                packets,
                [](const DrawPacket& packet)
                {
                    return packet.clipBounds.has_value() &&
                        NearlyEqual(packet.clipBounds->x, -40.0F) &&
                        NearlyEqual(packet.clipBounds->y, -20.0F) &&
                        NearlyEqual(packet.clipBounds->width, 80.0F) &&
                        NearlyEqual(packet.clipBounds->height, 40.0F);
                }),
            "Visual2D draw packets inherit a parent-local clip rectangle");
        Check(
            std::ranges::any_of(
                packets,
                [](const DrawPacket& packet)
                {
                    const auto* rectangle = std::get_if<RectanglePacket>(&packet.content);
                    return rectangle != nullptr &&
                        NearlyEqual(rectangle->cornerRadius, 6.0F);
                }),
            "Visual2D Sprite packets retain their local corner radius");

        Visual2DInputRouter router;
        router.Process(
            canvas,
            {{50.0F, 0.0F}, true, true, true, false, 0.0F, 10});
        Check(
            router.CapturedNode() != child.Id(),
            "Visual2D clipping rejects pointer hits outside the viewport");
        router.Process(
            canvas,
            {{50.0F, 0.0F}, true, false, false, true, 0.0F, 15});
        router.Process(
            canvas,
            {{30.0F, 0.0F}, true, true, true, false, 0.0F, 20});
        Check(
            router.CapturedNode() == child.Id(),
            "Visual2D clipping preserves pointer hits inside the viewport");
        router.Reset(canvas);

        viewport.ClearClipRect();
        Check(
            !viewport.ClipRect().has_value(),
            "Visual2D clip rectangles can be cleared at runtime");
    }

    // The paint order of the children follows adding, removing and z index changes: by z index, and by creation order
    // among equals. Checked against a model on a tree of 2,000 children.
    void TestVisual2DPaintOrderUpkeep()
    {
        struct Entry
        {
            int z{};
            bool alive{true};
            NodeId id{};
        };
        constexpr int ChildCount = 2000;
        Visual2DCanvas canvas({240.0F, 140.0F}, CanvasScaleMode::Fixed);
        std::vector<Entry> model;
        std::vector<Visual2DNode*> nodes;
        for (int i = 0; i < ChildCount; ++i)
        {
            auto& label = CreateLabel(canvas.Root(), {0, 0, 20, 10}, std::to_wstring(i));
            label.SetZIndex((i * 7919) % 13 - 6);
            model.push_back({(i * 7919) % 13 - 6, true, label.Id()});
            nodes.push_back(&label);
        }
        const auto expectedOrder = [&model] {
            std::vector<int> order;
            for (std::size_t i = 0; i < model.size(); ++i)
                if (model[i].alive)
                    order.push_back(static_cast<int>(i));
            std::stable_sort(order.begin(), order.end(), [&model](const int left, const int right) {
                return model[static_cast<std::size_t>(left)].z < model[static_cast<std::size_t>(right)].z;
            });
            return order;
        };
        const auto drawnOrder = [&canvas] {
            std::vector<int> order;
            for (const DrawPacket& packet : canvas.BuildDrawList())
                if (const auto* text = TextContentOf(packet))
                    order.push_back(std::stoi(std::wstring(text->value)));
            return order;
        };
        Check(drawnOrder() == expectedOrder(), "2,000 children paint by z index, then by creation order");
        for (int i = 0; i < ChildCount; i += 3)
        {
            const bool removed = canvas.RemoveNode(model[static_cast<std::size_t>(i)].id);
            model[static_cast<std::size_t>(i)].alive = false;
            Check(removed, "a child is removed");
        }
        Check(drawnOrder() == expectedOrder(), "removing every third child keeps the paint order");
        for (int i = 1; i < ChildCount; i += 4)
        {
            if (!model[static_cast<std::size_t>(i)].alive)
                continue;
            model[static_cast<std::size_t>(i)].z = (i * 31) % 9 - 4;
            nodes[static_cast<std::size_t>(i)]->SetZIndex(model[static_cast<std::size_t>(i)].z);
        }
        Check(drawnOrder() == expectedOrder(), "changing z indices keeps creation order among equals");
        auto& late = CreateLabel(canvas.Root(), {0, 0, 20, 10}, std::to_wstring(ChildCount));
        late.SetZIndex(-4);
        model.push_back({-4, true, late.Id()});
        Check(drawnOrder() == expectedOrder(), "a child added later paints after the children with its z index");
    }

    void TestVisual2DTreeZOrder()
    {
        Visual2DCanvas canvas(
            {240.0F, 140.0F},
            CanvasScaleMode::Fixed);
        auto& front = CreateButton(
            canvas.Root(),
            {-80.0F, -18.0F, 100.0F, 48.0F},
            L"Front");
        front.SetZIndex(10);
        auto& back = CreateButton(
            canvas.Root(),
            {-100.0F, -50.0F, 180.0F, 100.0F},
            L"Back");

        const std::vector<DrawPacket> commands =
            canvas.BuildDrawList();
        Check(!commands.empty() && TextContentOf(commands.back()) && TextContentOf(commands.back())->value == L"Front",
              "larger sibling Z-index paints its complete subtree last");

        Visual2DInputRouter router;
        router.Process(
            canvas,
            {{-60.0F, 10.0F}, true, true, true, false, 0.0F, 10});
        router.Process(
            canvas,
            {{-60.0F, 10.0F}, true, false, false, true, 0.0F, 20});
        std::vector<Action> actions = canvas.TakeActions();
        Check(
            actions.size() == 1 && actions.front().source == front.Id(),
            "hit testing uses the reverse of sibling paint order");

        back.SetZIndex(20);
        const std::vector<DrawPacket> reorderedCommands =
            canvas.BuildDrawList();
        Check(!reorderedCommands.empty() && TextContentOf(reorderedCommands.back()) &&
                  TextContentOf(reorderedCommands.back())->value == L"Back",
              "changing a sibling Z-index invalidates the cached paint order");

        router.Process(
            canvas,
            {{-60.0F, 10.0F}, true, true, true, false, 0.0F, 25});
        router.Process(
            canvas,
            {{-60.0F, 10.0F}, true, false, false, true, 0.0F, 26});
        actions = canvas.TakeActions();
        Check(
            actions.size() == 1 && actions.front().source == back.Id(),
            "hit testing observes a dynamically changed cached Z-order");

        // This point is inside only the larger back widget, so its displayed
        // rectangle and interactive region must still agree.
        router.Process(
            canvas,
            {{-90.0F, 40.0F}, true, true, true, false, 0.0F, 30});
        router.Process(
            canvas,
            {{-90.0F, 40.0F}, true, false, false, true, 0.0F, 40});
        actions = canvas.TakeActions();
        Check(
            actions.size() == 1 && actions.front().source == back.Id(),
            "a widget hit box matches its rendered bounds");
    }

    void TestVisual2DAnchorsAndComponents()
    {
        const Visual2DCanvas panelCanvas(
            {320.0F, 210.0F},
            CanvasScaleMode::Fixed);
        const auto panelPoint = MapScreenPointer(
            {40.0F, 50.0F},
            {1280.0F, 720.0F},
            panelCanvas,
            {20.0F, 30.0F});
        Check(
            panelPoint.has_value() &&
                NearlyEqual(panelPoint->x, -140.0F) &&
                NearlyEqual(panelPoint->y, 85.0F),
            "a panel-sized Canvas maps from its independent screen origin");
        const auto capturedOutsidePanel = MapScreenPointer(
            {500.0F, 400.0F},
            {1280.0F, 720.0F},
            panelCanvas,
            {20.0F, 30.0F});
        Check(
            capturedOutsidePanel.has_value() &&
                capturedOutsidePanel->x >
                    panelCanvas.LogicalSize().width * 0.5F &&
                capturedOutsidePanel->y <
                    -panelCanvas.LogicalSize().height * 0.5F,
            "Canvas mapping preserves screen-valid drag positions outside a panel");

        Visual2DCanvas canvas;
        canvas.SetViewportSize({2560.0F, 1080.0F});
        Check(
            NearlyEqual(canvas.PixelScale(), 1.5F) &&
                NearlyEqual(canvas.LogicalSize().height, 720.0F) &&
                NearlyEqual(canvas.LogicalSize().width, 2560.0F / 1.5F),
            "fixed-height Canvas scales from 720 vertical design pixels");
        const auto topLeft = MapScreenPointer(
            {0.0F, 0.0F},
            {2560.0F, 1080.0F},
            canvas);
        const auto bottomRight = MapScreenPointer(
            {2560.0F, 1080.0F},
            {2560.0F, 1080.0F},
            canvas);
        Check(
            topLeft.has_value() && bottomRight.has_value() &&
                NearlyEqual(
                    topLeft->x,
                    -canvas.LogicalSize().width * 0.5F) &&
                NearlyEqual(
                    topLeft->y,
                    canvas.LogicalSize().height * 0.5F) &&
                NearlyEqual(
                    bottomRight->x,
                    canvas.LogicalSize().width * 0.5F) &&
                NearlyEqual(
                    bottomRight->y,
                    -canvas.LogicalSize().height * 0.5F),
            "screen corners map to a centered Canvas with positive Y upward");
        Check(
            !canvas.RemoveNode(
                canvas.AnchorNode(Anchor::TopLeft).Id()),
            "reserved Canvas anchor nodes cannot be deleted");

        auto& centered = canvas.CreateNode(
            Anchor::Center,
            "CenteredSprite");
        centered.SetBounds({0.0F, 0.0F, 100.0F, 60.0F});
        centered.AddComponent<SpriteVisualComponent>();
        centered.AddComponent<RectangleCollider2DComponent>();
        centered.AddComponent<PointerReceiverComponent>();
        const Rect centeredBounds = centered.BoundsInCanvas();
        Check(
            NearlyEqual(
                centeredBounds.x,
                -50.0F) &&
                NearlyEqual(centeredBounds.y, -30.0F),
            "center anchor fixes a node around the screen center");

        auto& right = canvas.CreateNode(
            Anchor::TopRight,
            "RightSprite");
        right.SetBounds({-20.0F, -20.0F, 100.0F, 50.0F});
        right.AddComponent<SpriteVisualComponent>();
        const Rect rightBounds = right.BoundsInCanvas();
        Check(
            NearlyEqual(
                rightBounds.x + rightBounds.width,
                canvas.LogicalSize().width * 0.5F - 20.0F) &&
                NearlyEqual(
                    rightBounds.y + rightBounds.height,
                    canvas.LogicalSize().height * 0.5F - 20.0F),
            "right anchor keeps a fixed inward offset after aspect changes");

        Check(
            centered.RemoveComponent<PointerReceiverComponent>() &&
                centered.GetComponent<
                    PointerReceiverComponent>() == nullptr,
            "Visual2D behavior components can be removed at runtime");

        centered.Transform().SetRotationRollPitchYaw(
            0.0F,
            0.0F,
            QuarterPi);
        Visual2DInputRouter router;
        const Point centerPoint{
            0.0F,
            0.0F};
        router.Process(
            canvas,
            {centerPoint, true, true, true, false, 0.0F, 10});
        Check(
            router.CapturedNode() == centered.Id(),
            "rotated Sprite collision uses the same Transform as rendering");
        router.Reset(canvas);
    }
}

int TestCollisionAndVisual2D()
{
    failureCount = 0;
    {

        Visual2DCanvas canvas;
        auto &label = CreateLabel(canvas.Root(), {0, 0, 120, 32}, L"Snapshot");
        auto &text = *label.GetComponent<TextVisualComponent>();
        auto first = canvas.BuildDrawList();
        const auto source = TextOf(first.back()).text;
        text.SetText(L"Snapshot");
        text.SetFont(text.Font());
        text.SetTextColor({1, 0, 0, 1});
        text.SetTextOffset({-20, 0});
        text.SetRepeatOffset(Point{200, 0});
        const auto moved = canvas.BuildDrawList();
        Check(moved.size() == 2 && TextOf(moved[0]).text == source && TextOf(moved[1]).text == source &&
                  TextOf(moved[0]).textOffset.x == -20 && TextOf(moved[1]).textOffset.x == 180,
              "Position, color and a repeated copy preserve immutable text content");
        TextOf(moved[0]).measurement->size = Size{220, 20};
        Check(text.MeasuredSize() && text.MeasuredSize()->width == 220,
              "Backend measurement is available in logical Canvas units");
        text.SetText(L"Changed");
        const auto changed = canvas.BuildDrawList();
        Check(TextOf(changed[0]).text != source && source->value == L"Snapshot" && !text.MeasuredSize(),
              "Content changes publish a new snapshot and reset its measurement");
        text.SetFontWeight(800);
        const auto weighted = canvas.BuildDrawList();
        Check(text.FontWeight() == 800 && TextOf(weighted[0]).text != TextOf(changed[0]).text &&
                  TextOf(weighted[0]).text->fontWeight == 800 && TextOf(changed[0]).text->fontWeight == 400,
              "Font weight changes invalidate shaping without mutating retained content");
        text.SetFontWeight(800);
        Check(TextOf(canvas.BuildDrawList()[0]).text == TextOf(weighted[0]).text, "An unchanged weight preserves content");
        // A weight outside 1..999 breaks the contract and ends the process (CoreContractTests, text-font-weight).
    }
    {

        struct BatchVisual final : Visual2DComponent
        {
            std::vector<DrawPacket> commands;
            void AppendDrawPackets(std::vector<DrawPacket> &output) const override
            { output.insert(output.end(), commands.begin(), commands.end()); }
        };
        Visual2DCanvas canvas;
        auto &node = canvas.CreateNode(Anchor::TopLeft, "Immutable batch");
        node.SetBounds({20, 30, 200, 100});
        node.SetClipRect(Rect{0, 0, 150, 80});
        auto &visual = node.AddComponent<BatchVisual>();
        auto geometry = std::make_shared<const std::vector<RectanglePrimitive>>(
            std::vector<RectanglePrimitive>{{{1, 2, 3, 4}, {1, 0, 0, .5F}, 2},
                                               {{5, 6, 7, 8}, {0, 1, 0, 1}, 0}});
        DrawPacket batch;
        batch.content = RectangleBatchPacket{geometry};
        DrawPacket text;
        text.content = TextPacket{
            std::make_shared<TextContent>(TextContent{L"after geometry", {}, 18, TextAlignment::Leading})};
        visual.commands = {batch, text};
        auto retained = canvas.BuildDrawList();
        visual.commands.clear();
        geometry.reset();
        std::vector<DrawPacket> expanded;
        ForEachDrawPrimitive(retained, [&](const auto &primitive) { expanded.push_back(primitive); });
        Check(retained.size() == 2 && DrawPrimitiveCount(retained) == 3 && expanded.size() == 3 &&
                  expanded[0].bounds.x == 1 && expanded[1].color.green == 1 && TextContentOf(expanded[2]) &&
                  TextContentOf(expanded[2])->value == L"after geometry" &&
                  std::get<RectanglePacket>(expanded[0].content).cornerRadius == 2 &&
                  expanded[0].clipBounds && retained[0].clipBounds &&
                  expanded[0].clipBounds->x == retained[0].clipBounds->x &&
                  expanded[0].nodeTransform.m[3][0] == retained[0].nodeTransform.m[3][0],
              "Immutable rectangle batches retain lifetime, primitive order, transform and clipping.");
    }
    failureCount += TestInputState();
    TestManagedScreenVisual2D();
    TestPublicMathTransforms();
    TestLazyValue();
    TestLazyWorkIsDoneOnRead();
    TestCameraMatrices();
    TestPerspectiveFrustum();
    TestOrthographicFrustum();
    TestTransformHierarchyUpkeep();
    TestFrustumAndWorldBoundsUpdates();
    TestPlaneAndLines();
    TestTwoDimensionalQueries();
    TestThreeDimensionalVolumes();
    TestTriangleAndUvSurfaces();
    TestMeshUvNearestTriangle();
    TestCustomColliderExceptions();
    TestRouterNodeRemovedByHandler();
    failureCount += TestVisual2DUpdates();
    failureCount += TestCoreContracts();
    TestVisual2DRouting();
    TestVisual2DClipping();
    TestVisual2DTreeZOrder();
    TestVisual2DPaintOrderUpkeep();
    TestVisual2DAnchorsAndComponents();

    if (failureCount != 0)
    {
        std::cerr << failureCount << " engine test(s) failed.\n";
        return 1;
    }

    std::cout << "All CPU Camera, collision, input, and Visual2D tests passed.\n";
    return 0;
}
