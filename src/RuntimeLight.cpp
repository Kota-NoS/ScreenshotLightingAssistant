#include "PCH.h"
#include "RuntimeLight.h"
#include "PhotoEffectMotion.h"
#include <Windows.h>
#include <chrono>
#include <mutex>
#include <thread>

namespace ScreenshotLightingAssistant::RuntimeLight
{
    namespace
    {
        using IsPhotoModeActiveFunction = std::uint8_t (*)();

        IsPhotoModeActiveFunction PhotoModeActiveFunction()
        {
            static const auto function = []() -> IsPhotoModeActiveFunction {
                // Current releases use po3_PhotoMode.dll; retain the legacy
                // spelling so the compatibility path also works with older builds.
                auto* module = GetModuleHandleW(L"po3_PhotoMode.dll");
                if (!module) { module = GetModuleHandleW(L"PhotoMode.dll"); }
                return module ? reinterpret_cast<IsPhotoModeActiveFunction>(
                    GetProcAddress(module, "IsPhotoModeActive")) : nullptr;
            }();
            return function;
        }

        bool PhotoModeIsActive()
        {
            const auto function = PhotoModeActiveFunction();
            return function && function() != 0;
        }

        bool GameProcessOwnsForegroundWindow()
        {
            const auto window = GetForegroundWindow();
            if (!window) { return false; }
            DWORD process{};
            GetWindowThreadProcessId(window, &process);
            return process == GetCurrentProcessId();
        }

        std::uint8_t AsyncToolWindowModifierMask()
        {
            std::uint8_t result{};
            if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) {
                result |= kToolWindowModifierShift;
            }
            if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) {
                result |= kToolWindowModifierControl;
            }
            if ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0) {
                result |= kToolWindowModifierAlt;
            }
            return result;
        }

        RE::NiCamera* PlayerWorldCamera(RE::NiNode* cameraRoot)
        {
            if (!cameraRoot) { return nullptr; }
            // Use the NiCamera that renders the current player view. The world
            // scene graph's camera pointer can temporarily refer to another
            // render pass, which makes cursor rays disagree with the picture.
            for (auto& child : cameraRoot->GetChildren()) {
                if (auto* camera = netimmerse_cast<RE::NiCamera*>(child.get())) {
                    return camera;
                }
            }
            return nullptr;
        }

        std::string PhotoEffectMeshPath(PhotoEffectType type, int lifetimeVariant,
            bool orbit, int orbitDirection)
        {
            constexpr std::array lifetimePercent{50, 75, 100, 125, 150, 175, 200};
            const char* effect = type == PhotoEffectType::SakuraPetals ? "sakura_petals" :
                type == PhotoEffectType::MagicStars ? "magic_stars" :
                type == PhotoEffectType::AutumnLeaves ? "autumn_leaves" :
                type == PhotoEffectType::SnowCrystals ? "snow_crystals" :
                IsFeatherPhotoEffect(type) ? "white_feathers" :
                type == PhotoEffectType::PopStars ? "pop_stars" : "luminous_motes";
            const char* motionSuffix = !orbit ? "" :
                (orbitDirection < 0 ? "_orbit_ccw" : "_orbit_cw");
            // Always load the high-capacity mesh. Its posed emitter-rate
            // interpolator is overwritten below, so density is continuous while
            // the particle capacity remains sufficient at the maximum lifetime.
            return std::format("ScreenshotLightingAssistant\\effects\\{}_high{}_l{:03}.nif",
                effect, motionSuffix,
                lifetimePercent[static_cast<std::size_t>(lifetimeVariant)]);
        }

        std::vector<RE::NiParticleSystem*> FindPhotoEffectParticleSystems(
            RE::NiAVObject* object, PhotoEffectType type)
        {
            std::vector<RE::NiParticleSystem*> result;
            if (!object) { return result; }

            const auto addNamed = [&](const std::string& name) {
                auto* named = object->GetObjectByName(RE::BSFixedString{name});
                auto* particles = named ? named->AsParticlesGeom() : nullptr;
                if (auto* system = netimmerse_cast<RE::NiParticleSystem*>(particles)) {
                    result.push_back(system);
                }
            };
            if (type == PhotoEffectType::AutumnLeaves) {
                for (std::size_t index = 1; index <= 4; ++index) {
                    addNamed(std::format("SLA Autumn Leaves Particles {}", index));
                }
            } else if (IsFeatherPhotoEffect(type)) {
                for (std::size_t index = 1; index <= 4; ++index) {
                    addNamed(std::format("SLA White Feathers Particles {}", index));
                }
            } else if (type == PhotoEffectType::PopStars) {
                for (std::size_t index = 1; index <= 4; ++index) {
                    addNamed(std::format("SLA Pop Stars Particles {}", index));
                }
            } else if (type == PhotoEffectType::SnowCrystals) {
                for (std::size_t index = 1; index <= 4; ++index) {
                    addNamed(std::format("SLA Snow Crystals Particles {}", index));
                }
            } else {
                addNamed(type == PhotoEffectType::SakuraPetals ?
                    "SLA Sakura Petals Particles" : type == PhotoEffectType::MagicStars ?
                    "SLA Magic Stars Particles" : "SLA Luminous Motes Particles");
            }
            return result;
        }

        RE::NiAVObject* FindPhotoEffectEmitterNode(RE::NiAVObject* object,
            PhotoEffectType type)
        {
            if (!object) { return nullptr; }
            const RE::BSFixedString name(type == PhotoEffectType::SakuraPetals ?
                "SLA Sakura Petals Emitter" : type == PhotoEffectType::MagicStars ?
                "SLA Magic Stars Emitter" : type == PhotoEffectType::AutumnLeaves ?
                "SLA Autumn Leaves Emitter" : IsFeatherPhotoEffect(type) ?
                "SLA White Feathers Emitter" : type == PhotoEffectType::PopStars ?
                "SLA Pop Stars Emitter" : type == PhotoEffectType::SnowCrystals ?
                "SLA Snow Crystals Emitter" : "SLA Luminous Motes Emitter");
            return object->GetObjectByName(name);
        }

        RE::NiPSysGravityModifier* FindPhotoEffectGravity(RE::NiParticleSystem* system)
        {
            if (!system) { return nullptr; }
            for (auto& modifier : system->GetParticleSystemRuntimeData().modifierList) {
                if (auto* gravity = netimmerse_cast<RE::NiPSysGravityModifier*>(modifier.get())) {
                    return gravity;
                }
            }
            return nullptr;
        }

        RE::NiFloatInterpolator* FindPhotoEffectEmissionRate(RE::NiParticleSystem* system)
        {
            if (!system) { return nullptr; }
            for (auto* controller = system->GetControllers(); controller;
                controller = controller->GetNext()) {
                auto* interpolated = netimmerse_cast<RE::NiInterpController*>(controller);
                if (!interpolated) { continue; }
                const auto count = interpolated->GetInterpolatorCount();
                for (std::uint16_t index = 0; index < count; ++index) {
                    auto* value = netimmerse_cast<RE::NiFloatInterpolator*>(
                        interpolated->GetInterpolator(index));
                    // The authored emitter uses one posed float. Refuse to edit an
                    // animated curve belonging to an unexpected controller.
                    if (value && !value->floatData) { return value; }
                }
            }
            return nullptr;
        }

        void ApplyPhotoEffectParticleSize(RE::NiParticleSystem* system, float size)
        {
            if (!system) { return; }
            auto* particleData = system->GetParticlesRuntimeData().particleData.get();
            if (!particleData) { return; }
            auto& runtimeData = particleData->GetParticlesRuntimeData();
            if (!runtimeData.sizes) { return; }

            // NiPSysData owns one size multiplier per particle slot. Writing the
            // requested multiplier here changes the billboard itself without
            // scaling world-space positions around the exterior cell origin.
            std::fill_n(runtimeData.sizes, runtimeData.maxNumVertices, size);
        }

        struct OwnedEffectShader
        {
            RE::NiPointer<RE::BSEffectShaderProperty> property;
            float authoredBaseRed{1.0F};
            float authoredBaseGreen{1.0F};
            float authoredBaseBlue{1.0F};
            float authoredBaseColorScale{1.0F};
            bool blackFeatherTextureApplied{};
        };

        bool ApplyBlackFeatherTexture(RE::BSEffectShaderMaterial* material)
        {
            if (!material) { return false; }
            RE::NiPointer<RE::NiTexture> loadedTexture;
            RE::BSShaderManager::GetTexture(kBlackFeatherTexturePath, true,
                loadedTexture, false);
            auto* sourceTexture = loadedTexture ?
                netimmerse_cast<RE::NiSourceTexture*>(loadedTexture.get()) : nullptr;
            if (!sourceTexture) {
                logger::warn("Black feather texture could not be loaded: {}",
                    kBlackFeatherTexturePath);
                return false;
            }
            material->sourceTexture.reset(sourceTexture);
            material->sourceTexturePath = kBlackFeatherTexturePath;
            return true;
        }

        std::optional<OwnedEffectShader> FindPhotoEffectShader(RE::NiParticleSystem* system,
            PhotoEffectType type)
        {
            if (!system) { return std::nullopt; }
            auto* base = system->GetGeometryRuntimeData().shaderProperty.get();
            auto* property = base ? netimmerse_cast<RE::BSEffectShaderProperty*>(base) : nullptr;
            auto* material = property ? property->GetMaterial() : nullptr;
            if (!property || !material) { return std::nullopt; }
            const bool blackTextureApplied = type == PhotoEffectType::BlackFeathers &&
                ApplyBlackFeatherTexture(material);
            return OwnedEffectShader{RE::NiPointer<RE::BSEffectShaderProperty>{property},
                material->baseColor.red, material->baseColor.green, material->baseColor.blue,
                material->baseColorScale, blackTextureApplied};
        }

        void ApplyPhotoEffectAppearance(OwnedEffectShader& shader, PhotoEffectType type,
            float opacity, float brightness)
        {
            if (!shader.property) { return; }
            auto* material = shader.property->GetMaterial();
            if (!material) { return; }

            // Skyrim's effect-shader path applies base-colour alpha and then
            // source-alpha blending, producing an extra alpha attenuation. Remove
            // that internal factor from colour intensity while leaving coverage
            // at the requested opacity. This makes the UI's opacity x brightness
            // guide useful without respawning or moving live particles.
            auto tint = PhotoEffectTint(type);
            if (type == PhotoEffectType::BlackFeathers &&
                !shader.blackFeatherTextureApplied) {
                // A missing optional texture must never turn black feathers back
                // into white ones. The compensated graphite tint also preserves
                // the alpha43 peak contribution after neutralizing the shared NIF.
                tint = BlackFeatherFallbackTint();
            }
            material->baseColor.red = shader.authoredBaseRed * tint.red;
            material->baseColor.green = shader.authoredBaseGreen * tint.green;
            material->baseColor.blue = shader.authoredBaseBlue * tint.blue;
            material->baseColor.alpha = opacity;
            material->baseColorScale = shader.authoredBaseColorScale *
                PhotoEffectMaterialBrightnessScale(opacity, brightness);
        }

        struct Runtime final : RE::BSTEventSink<RE::MenuOpenCloseEvent>, RE::BSTEventSink<RE::InputEvent*>
        {
            std::mutex mutex;
            LightSession session;
            Localization::Message status = "停止中 : 撮影3灯＋フェイスライトを試せます。";
            bool statusImportant{};
            std::atomic_bool queued = false;
            std::atomic_bool dirty = false;
            std::atomic_bool ownsLight = false; // true if ANY owned point exists
            std::atomic_bool persistentFaceActive = false;
            std::atomic_bool persistentFaceWaiting = false;
            std::atomic_bool persistentFaceUsesPhotoLight = false;
            std::atomic_bool screenPlacementActive = false;
            std::atomic_bool screenPlacementWaiting = false;
            std::atomic_bool backgroundLightActive = false;
            std::atomic_bool ownsEffect = false;
            std::atomic_size_t activePhotoEffectCount = 0;
            std::atomic<std::uint64_t> persistentSaveRevision = 0;
            std::atomic<std::uint64_t> toolWindowSaveRevision = 0;
            std::atomic_bool toolWindowToggleRequested = false;
            PersistentFaceSettings persistentFace;
            std::filesystem::path persistentFacePath;
            std::string persistentFaceError;
            std::string persistentHotkeyName = "未設定";
            std::string persistentGamepadHotkeyName = "未設定";
            bool persistentHotkeyCapture = false;
            bool persistentGamepadCapture = false;
            ToolWindowHotkeySettings toolWindowHotkey;
            ToolWindowModifierState toolWindowModifiers;
            std::filesystem::path toolWindowHotkeyPath;
            std::string toolWindowHotkeyError;
            std::string toolWindowHotkeyName = "未設定";
            bool toolWindowHotkeyCapture = false;
            bool toolWindowKeyDown = false;
            bool photoModeToolWindowFallbackActive = false;
            PhotoEffectSettings photoEffect;
            BackgroundLightSettings backgroundLight;
            bool backgroundLightFailed{};
            struct ScreenPlacementRequest
            {
                bool enabled{};
                bool positioning{};
                bool confirmRequested{};
                bool settingsRemembered{};
                bool positionRemembered{};
                float normalizedX{0.5F};
                float normalizedY{0.5F};
                float x{};
                float y{};
                float width{1.0F};
                float height{1.0F};
                std::uint64_t revision{};
                LightSettings light{};
            } screenPlacement;
            PersistentGamepadHoldGate persistentGamepadHold;
            struct TargetCommand {
                std::uint64_t epoch;
                TargetAction action;
                std::uint64_t revision;
                std::size_t index;
            };
            std::optional<TargetCommand> targetCommand;
            View targetView;
            std::uint64_t targetWorld = 1;
            std::uint64_t appliedTargetWorld = 0;
            // Game-task-only handles. Never resolve actors from an ImGui callback.
            RE::ActorHandle targetHandle;
            std::vector<RE::ActorHandle> candidateHandles;
            std::uint64_t candidateRevision = 0;
            RE::FormID playerCellID = 0;
            bool initialized = false;
            bool loadingMenu = false;
            bool mainMenu = false;

            // Accessed only from one-shot SKSE game tasks. Never serialized.
            RE::NiPointer<RE::ShadowSceneNode> scene;
            struct OwnedLight
            {
                RE::NiPointer<RE::NiPointLight> point;
                RE::NiPointer<RE::BSLight> registration;
                std::optional<LightRegistrationSettings> registeredSettings;
                std::optional<int> appliedType;
            };
            std::array<OwnedLight, kRuntimeLightCount> lights;
            struct OwnedParticleField
            {
                RE::NiPointer<RE::BSTempEffectParticle> effect;
                RE::NiPointer<RE::NiAVObject> emitterNode;
                std::vector<RE::NiPointer<RE::NiParticleSystem>> particleSystems;
                std::vector<RE::NiPointer<RE::NiPSysGravityModifier>> gravities;
                std::vector<RE::NiPointer<RE::NiFloatInterpolator>> emissionRates;
                std::vector<OwnedEffectShader> shaders;
                int lifetimeVariant{-1};
                PhotoEffectType type{PhotoEffectType::LuminousMotes};
                bool orbit{};
                int orbitDirection{1};
                RE::FormID cellID{};
                std::uint8_t motionSearchAttempts{};
            };
            OwnedParticleField particleField;
            std::optional<CameraBasis> basis;
            std::optional<LightVector> screenPlacementWorldPosition;
            std::uint64_t appliedScreenPlacementRevision{};
            std::uint64_t appliedEpoch = 0;
            std::uint64_t appliedAlignment = 0;
            RE::FormID cellID = 0;
            bool headFallback = false;
            bool positionFallback = false;

            static Runtime& Get()
            {
                // Process lifetime: no NiPointer destruction or thread join in DLL detach
                // after Skyrim's allocator/renderer has already shut down.
                static auto* runtime = new Runtime;
                return *runtime;
            }

            View Read()
            {
                std::scoped_lock lock(mutex);
                auto result = targetView;
                result.session = session.Get();
                result.status = status;
                result.statusImportant = statusImportant;
                result.persistentFace = persistentFace;
                result.persistentFaceActive = persistentFaceActive.load();
                result.persistentFaceWaiting = persistentFaceWaiting.load();
                result.persistentFaceUsesPhotoLight = persistentFaceUsesPhotoLight.load();
                result.persistentHotkeyCapture = persistentHotkeyCapture;
                result.persistentHotkeyName = persistentHotkeyName;
                result.persistentGamepadCapture = persistentGamepadCapture;
                result.persistentGamepadHotkeyName = persistentGamepadHotkeyName;
                result.persistentFaceError = persistentFaceError;
                result.toolWindowHotkey = toolWindowHotkey;
                result.toolWindowHotkeyCapture = toolWindowHotkeyCapture;
                result.toolWindowHotkeyName = toolWindowHotkeyName;
                result.toolWindowHotkeyError = toolWindowHotkeyError;
                result.photoEffect = photoEffect;
                result.backgroundLight = backgroundLight;
                result.backgroundLightActive = backgroundLightActive.load();
                result.backgroundLightFailed = backgroundLightFailed;
                result.activePhotoEffects = activePhotoEffectCount.load();
                result.screenPlacement.enabled = screenPlacement.enabled;
                result.screenPlacement.positioning = screenPlacement.positioning;
                result.screenPlacement.active = screenPlacementActive.load();
                result.screenPlacement.waiting = screenPlacementWaiting.load();
                result.screenPlacement.settingsRemembered = screenPlacement.settingsRemembered;
                result.screenPlacement.positionRemembered = screenPlacement.positionRemembered;
                result.screenPlacement.normalizedX = screenPlacement.normalizedX;
                result.screenPlacement.normalizedY = screenPlacement.normalizedY;
                result.screenPlacement.x = screenPlacement.x;
                result.screenPlacement.y = screenPlacement.y;
                result.screenPlacement.width = screenPlacement.width;
                result.screenPlacement.height = screenPlacement.height;
                result.screenPlacement.light = screenPlacement.light;
                return result;
            }
            LightSessionSnapshot Request()
            {
                std::scoped_lock lock(mutex);
                return session.Get();
            }
            PersistentFaceSettings PersistentRequest()
            {
                std::scoped_lock lock(mutex);
                return persistentFace;
            }
            PhotoEffectSettings EffectRequest()
            {
                std::scoped_lock lock(mutex);
                return photoEffect;
            }
            BackgroundLightSettings BackgroundRequest()
            {
                std::scoped_lock lock(mutex);
                return backgroundLight;
            }
            // Called with mutex held.
            void DisarmBackgroundLight()
            {
                backgroundLight.enabled = false;
                backgroundLightFailed = false;
            }
            void FailBackgroundLight(std::uint64_t epoch, const BackgroundLightSettings& requested)
            {
                ClearSlot(kBackgroundRuntimeSlot);
                std::scoped_lock lock(mutex);
                if (session.Get().epoch == epoch && backgroundLight == requested) {
                    backgroundLight.enabled = false;
                    backgroundLightFailed = true;
                }
                logger::warn("Background light unavailable; existing lights were retained");
            }
            ScreenPlacementRequest ScreenPlacementRequestCopy()
            {
                std::scoped_lock lock(mutex);
                return screenPlacement;
            }
            bool PersistentRequested()
            {
                std::scoped_lock lock(mutex);
                return persistentFace.featureEnabled && persistentFace.enabled;
            }
            bool Current(std::uint64_t epoch)
            {
                std::scoped_lock lock(mutex);
                return session.Get().epoch == epoch;
            }
            void Report(std::uint64_t epoch, const Localization::Message& message, bool important)
            {
                std::scoped_lock lock(mutex);
                if (session.Get().epoch == epoch) { status = message; statusImportant = important; }
            }
            void Halt(std::uint64_t epoch, const char* message)
            {
                {
                    std::scoped_lock lock(mutex);
                    if (session.Stop(epoch)) {
                        DisarmBackgroundLight();
                        status = message; statusImportant = true; targetView.targetBusy = false;
                    }
                }
                Clear();
                basis.reset();
                cellID = 0;
                dirty.store(true); // an armed persistent face light retries on the next safe task
                logger::info("Lighting session suspended: {}", message);
            }
            void ClearSlot(std::size_t slot)
            {
                auto& owned = lights[slot];
                if (slot == kBackgroundRuntimeSlot) { backgroundLightActive.store(false); }
                if (owned.point) {
                    // Extinguish first: renderer removal may be queued.
                    owned.point->GetLightRuntimeData().fade = 0.0F;
                    owned.point->SetAppCulled(true);
                }
                if (scene && owned.registration) {
                    scene->RemoveLight(owned.registration);
                    logger::info("Removed owned Light {}", slot + 1);
                }
                owned.registration.reset();
                owned.registeredSettings.reset();
                owned.appliedType.reset();
                owned.point.reset();
                ownsLight.store(std::any_of(lights.begin(), lights.end(),
                    [](const auto& light) { return static_cast<bool>(light.point); }));
            }
            void Clear()
            {
                for (std::size_t slot = 0; slot < lights.size(); ++slot) { ClearSlot(slot); }
                ClearEffects();
                scene.reset();
                persistentFaceActive.store(false);
                persistentFaceWaiting.store(false);
                persistentFaceUsesPhotoLight.store(false);
                screenPlacementActive.store(false);
                screenPlacementWaiting.store(false);
                screenPlacementWorldPosition.reset();
            }

            void ClearEffects()
            {
                if (particleField.effect) {
                    particleField.effect->lifetime = 0.0F;
                    if (particleField.effect->particleObject) {
                        particleField.effect->particleObject->SetAppCulled(true);
                    }
                    particleField.effect->Detach();
                }
                particleField = {};
                ownsEffect.store(false);
                activePhotoEffectCount.store(0);
            }

            void UpdateEffects(const PhotoEffectSettings& settings, RE::TESObjectCELL* cell,
                const LightVector& anchor, const CameraBasis& cameraBasis)
            {
                if (!settings.enabled || !cell) {
                    ClearEffects();
                    return;
                }

                const bool expired = particleField.effect &&
                    (particleField.effect->lifetime <= 0.0F ||
                        particleField.effect->age >= particleField.effect->lifetime - 5.0F);
                const bool variantChanged = particleField.effect &&
                    (particleField.type != settings.type ||
                        particleField.lifetimeVariant != PhotoEffectLifetimeVariant(settings.lifetime) ||
                        particleField.orbit != settings.orbit ||
                        particleField.orbitDirection != settings.orbitDirection);
                const bool cellChanged = particleField.effect && particleField.cellID != cell->GetFormID();
                if (expired || variantChanged || cellChanged) {
                    ClearEffects();
                }

                const RE::NiPoint3 position{
                    anchor.x,
                    anchor.y,
                    anchor.z + settings.verticalOffset * kUnitsPerMetre
                };
                if (!particleField.effect) {
                    const auto effectType = static_cast<std::size_t>(settings.type);
                    const int lifetimeVariant = PhotoEffectLifetimeVariant(settings.lifetime);
                    const auto mesh = PhotoEffectMeshPath(settings.type, lifetimeVariant,
                        settings.orbit, settings.orbitDirection);
                    auto* effect = cell->PlaceParticleEffect(3600.0F, mesh.c_str(),
                        RE::NiMatrix3{}, position, 1.0F, 0, nullptr);
                    if (!effect) {
                        logger::warn("Photo effect could not be spawned; type={}", effectType);
                        return;
                    }
                    particleField.effect.reset(effect);
                    particleField.lifetimeVariant = lifetimeVariant;
                    particleField.type = settings.type;
                    particleField.orbit = settings.orbit;
                    particleField.orbitDirection = settings.orbitDirection;
                    particleField.cellID = cell->GetFormID();
                    logger::info("Photo effect spawned; type={}, density={:.2f}, lifetime={:.2f}x, cell={:08X}",
                        effectType, settings.density, PhotoEffectLifetimeFromVariant(lifetimeVariant),
                        cell->GetFormID());
                }
                particleField.effect->particleEffectTransform.translate = position;
                particleField.effect->particleEffectTransform.scale = 1.0F;
                if (auto* object = particleField.effect->particleObject.get()) {
                    // particleEffectTransform is consumed while the async clone is
                    // created, but changing it later does not move the live NIF.
                    // Update the attached scene object itself so the world-space
                    // emitter follows the subject while already emitted motes keep
                    // their own world positions.
                    object->local.translate = position;
                    object->local.scale = 1.0F;
                    object->local.rotate = RE::NiMatrix3{};
                    if (settings.orbit) {
                        // Orbit meshes simulate in target-local space. Rotating their
                        // root therefore carries every live particle around the target,
                        // instead of relying on the engine's inconsistent vortex field.
                        object->local.rotate.MakeZRotation(
                            PhotoEffectOrbitAngle(settings, particleField.effect->age));
                    }
                    const auto expectedParticleSystems =
                        IsFourIdentityPhotoEffect(settings.type) ? 4U : 1U;
                    const auto componentsReady = [&]() {
                        return particleField.emitterNode &&
                            particleField.particleSystems.size() == expectedParticleSystems &&
                            particleField.gravities.size() == expectedParticleSystems &&
                            particleField.emissionRates.size() == expectedParticleSystems &&
                            particleField.shaders.size() == expectedParticleSystems;
                    };
                    if (!componentsReady() && particleField.motionSearchAttempts < 30) {
                        particleField.emitterNode.reset(
                            FindPhotoEffectEmitterNode(object, settings.type));
                        particleField.particleSystems.clear();
                        particleField.gravities.clear();
                        particleField.emissionRates.clear();
                        particleField.shaders.clear();
                        for (auto* system : FindPhotoEffectParticleSystems(object, settings.type)) {
                            particleField.particleSystems.emplace_back(system);
                            if (auto* gravity = FindPhotoEffectGravity(system)) {
                                particleField.gravities.emplace_back(gravity);
                            }
                            if (auto* rate = FindPhotoEffectEmissionRate(system)) {
                                particleField.emissionRates.emplace_back(rate);
                            }
                            if (auto shader = FindPhotoEffectShader(system, settings.type)) {
                                particleField.shaders.emplace_back(std::move(*shader));
                            }
                        }
                        ++particleField.motionSearchAttempts;
                        if (!componentsReady() && particleField.motionSearchAttempts == 30) {
                            logger::warn("Photo effect nodes are unavailable; size, spread, density or motion controls are waiting");
                        }
                    }
                    if (!particleField.emissionRates.empty()) {
                        const auto ratePerSystem =
                            PhotoEffectEmissionRate(settings.type, settings.density) /
                            static_cast<float>(particleField.emissionRates.size());
                        for (auto& rate : particleField.emissionRates) {
                            rate->floatValue = ratePerSystem;
                        }
                    }
                    if (particleField.emitterNode && !particleField.particleSystems.empty()) {
                        // The box emitter lives on its parent node. Scaling that node
                        // changes only the spawn field. Keep each child particle system
                        // at unit world scale and apply size through NiPSysData instead;
                        // scaling a world-space particle system also scales its stored
                        // positions around the cell origin, which can hide exterior
                        // particles until newly emitted ones refill the field.
                        particleField.emitterNode->local.scale = settings.spread;
                        for (auto& system : particleField.particleSystems) {
                            system->local.scale = PhotoEffectSpreadCompensation(settings.spread);
                            ApplyPhotoEffectParticleSize(system.get(), settings.size);
                        }
                    }
                    // During the asynchronous NIF clone, some components can appear
                    // one frame before the others. Wait for the complete set so a
                    // partially discovered material is never re-captured after its
                    // authored scale has already been multiplied.
                    if (componentsReady()) {
                        for (auto& shader : particleField.shaders) {
                            ApplyPhotoEffectAppearance(shader, settings.type,
                                settings.opacity, settings.brightness);
                        }
                    }
                    RE::NiUpdateData update{ particleField.effect->age,
                        RE::NiUpdateData::Flag::kDirty };
                    object->UpdateTransformAndBounds(update);
                    object->SetAppCulled(false);
                    if (!particleField.gravities.empty()) {
                        const auto motion = SamplePhotoEffectMotion(settings, cameraBasis,
                            particleField.effect->age);
                        for (auto& gravity : particleField.gravities) {
                            gravity->gravityAxis = {
                                motion.gravityAxis.x, motion.gravityAxis.y, motion.gravityAxis.z};
                            gravity->strength = motion.gravityStrength;
                            gravity->turbulence = motion.turbulence;
                            gravity->scale = motion.turbulenceScale;
                            gravity->worldAligned = true;
                        }
                    }
                } else {
                    activePhotoEffectCount.store(0);
                    return;
                }
                ownsEffect.store(true);
                activePhotoEffectCount.store(1);
            }

            void SetPersistentState(bool active, bool waiting, bool usesPhotoLight)
            {
                persistentFaceActive.store(active);
                persistentFaceWaiting.store(waiting);
                persistentFaceUsesPhotoLight.store(usesPhotoLight);
            }

            std::string ResolveHotkeyName(RE::INPUT_DEVICE device, std::uint32_t code)
            {
                if (code == kNoPersistentFaceHotkey) { return "未設定"; }
                RE::BSFixedString name;
                if (auto* input = RE::BSInputDeviceManager::GetSingleton();
                    input && input->GetButtonNameFromID(device,
                        static_cast<std::int32_t>(code), name) && !name.empty()) {
                    return name.c_str();
                }
                if (device == RE::INPUT_DEVICE::kGamepad) {
                    switch (code) {
                    case 0x0001: return "D-pad Up";
                    case 0x0002: return "D-pad Down";
                    case 0x0004: return "D-pad Left";
                    case 0x0008: return "D-pad Right";
                    case 0x0010: return "Start";
                    case 0x0020: return "Back";
                    case 0x0040: return "L3";
                    case 0x0080: return "R3";
                    case 0x0100: return "LB";
                    case 0x0200: return "RB";
                    case 0x0009: return "LT";
                    case 0x000A: return "RT";
                    case 0x1000: return "A / Cross";
                    case 0x2000: return "B / Circle";
                    case 0x4000: return "X / Square";
                    case 0x8000: return "Y / Triangle";
                    default: break;
                    }
                    return std::format("Gamepad 0x{:04X}", code);
                }
                return std::format("Keyboard 0x{:02X}", code);
            }

            std::string ResolveToolWindowHotkeyName(const ToolWindowHotkeySettings& settings)
            {
                if (settings.key == kNoToolWindowHotkey) { return "未設定"; }
                std::string result;
                if (settings.modifiers & kToolWindowModifierControl) { result += "Ctrl + "; }
                if (settings.modifiers & kToolWindowModifierShift) { result += "Shift + "; }
                if (settings.modifiers & kToolWindowModifierAlt) { result += "Alt + "; }
                result += ResolveHotkeyName(RE::INPUT_DEVICE::kKeyboard, settings.key);
                return result;
            }

            void SavePersistentConfiguration()
            {
                PersistentFaceSettings settings;
                std::filesystem::path path;
                {
                    std::scoped_lock lock(mutex);
                    settings = persistentFace;
                    path = persistentFacePath;
                }
                std::string error;
                const bool saved = SavePersistentFaceSettings(path, settings, error);
                {
                    std::scoped_lock lock(mutex);
                    persistentFaceError = std::move(error);
                }
                if (!saved) { logger::warn("Persistent face-light preference was not saved"); }
            }

            void SaveToolWindowHotkeyConfiguration()
            {
                ToolWindowHotkeySettings settings;
                std::filesystem::path path;
                {
                    std::scoped_lock lock(mutex);
                    settings = toolWindowHotkey;
                    path = toolWindowHotkeyPath;
                }
                std::string error;
                const bool saved = SaveToolWindowHotkeySettings(path, settings, error);
                {
                    std::scoped_lock lock(mutex);
                    toolWindowHotkeyError = std::move(error);
                }
                if (!saved) { logger::warn("Tool-window hotkey preference was not saved"); }
            }

            static LightVector Vec(const RE::NiPoint3& p) { return { p.x, p.y, p.z }; }
            LightVector Anchor(RE::Actor* actor, RE::NiAVObject* root)
            {
                positionFallback = false;
                headFallback = false;
                if (auto* chest = root->GetObjectByName(RE::BSFixedString("NPC Spine2 [Spn2]"))) {
                    return Vec(chest->world.translate);
                }
                if (auto* head = root->GetObjectByName(RE::BSFixedString("NPC Head [Head]"))) {
                    headFallback = true;
                    return Vec(head->world.translate);
                }
                positionFallback = true;
                auto anchor = Vec(actor->GetPosition());
                anchor.z += 1.2F * kUnitsPerMetre;
                return anchor;
            }


            void ResetTargetView()
            {
                // Caller holds mutex. Invalidate queued choices without touching handles.
                ++targetWorld;
                targetCommand.reset();
                targetView = {};
                targetView.targetRevision = targetWorld;
            }
            static bool Eligible(RE::Actor* actor, RE::PlayerCharacter* player)
            {
                if (!actor || !player || actor->IsDeleted() || actor->IsDisabled()) { return false; }
                auto* cell = actor->GetParentCell();
                auto* playerCell = player->GetParentCell();
                if (!cell || !playerCell || !cell->IsAttached()) { return false; }
                if (cell != playerCell && (!cell->IsExteriorCell() || !playerCell->IsExteriorCell() ||
                    actor->GetWorldspace() != player->GetWorldspace())) { return false; }
                auto* root = actor->Get3D(false);
                return root && (actor == player || root->GetObjectByName(RE::BSFixedString("NPC Head [Head]")) ||
                    root->GetObjectByName(RE::BSFixedString("NPC Spine2 [Spn2]")));
            }
            void ProcessTargetCommand()
            {
                std::optional<TargetCommand> command;
                std::uint64_t world;
                {
                    std::scoped_lock lock(mutex);
                    world = targetWorld;
                    command = std::exchange(targetCommand, std::nullopt);
                }
                if (world != appliedTargetWorld) {
                    targetHandle.reset();
                    candidateHandles.clear();
                    ++candidateRevision;
                    playerCellID = 0;
                    appliedTargetWorld = world;
                }
                if (!command) { return; }
                const auto request = Request();
                const auto finish = [&](const char* message) {
                    std::scoped_lock lock(mutex);
                    if (targetWorld == world) {
                        targetView.targetBusy = false;
                        targetView.targetNotice = message;
                    }
                };
                if (request.epoch != command->epoch || !request.ready || request.blocked) {
                    finish("状態が変わりました。対象を選び直してください。"); return;
                }
                auto* player = RE::PlayerCharacter::GetSingleton();
                auto* ui = RE::UI::GetSingleton();
                if (!player || !ui || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME) || ui->IsMenuOpen(RE::MainMenu::MENU_NAME)) {
                    finish("ロード完了後に対象を選んでください。"); return;
                }
                if (command->action == TargetAction::Refresh) {
                    std::vector<TargetCandidate> found;
                    std::vector<std::pair<RE::FormID, RE::ActorHandle>> handles;
                    // The engine supplies loaded references only; never force-load NPCs.
                    if (auto* tes = RE::TES::GetSingleton()) {
                        tes->ForEachReferenceInRange(player, kTargetSearchMetres * kUnitsPerMetre, [&](RE::TESObjectREFR* ref) {
                            auto* actor = ref ? ref->As<RE::Actor>() : nullptr;
                            if (actor != player && Eligible(actor, player)) {
                                const auto delta = actor->GetPosition() - player->GetPosition();
                                const float distance = delta.Length() / kUnitsPerMetre;
                                const char* name = actor->GetDisplayFullName();
                                found.push_back({actor->GetFormID(), name && *name ? name : "(NPC)", distance});
                                handles.emplace_back(actor->GetFormID(), actor->GetHandle());
                            }
                            return RE::BSContainer::ForEachResult::kContinue;
                        });
                    }
                    SortTargetCandidates(found);
                    std::vector<RE::ActorHandle> ordered;
                    for (const auto& entry : found) {
                        const auto it = std::find_if(handles.begin(), handles.end(), [&](const auto& e) { return e.first == entry.formID; });
                        ordered.push_back(it->second);
                    }
                    {
                        std::scoped_lock lock(mutex);
                        if (targetWorld != world || session.Get().epoch != command->epoch) {
                            if (targetWorld == world) { targetView.targetBusy = false; }
                            return;
                        }
                        candidateHandles = std::move(ordered);
                        targetView.candidates = std::move(found);
                        targetView.targetRevision = ++candidateRevision;
                        targetView.targetBusy = false;
                        targetView.targetNotice = "候補を更新しました。距離はプレイヤーからの距離です。";
                    }
                    return;
                }
                RE::NiPointer<RE::Actor> chosen;
                if (command->action == TargetAction::Player) { chosen.reset(player); }
                else if (command->action == TargetAction::Nearby) {
                    if (!ValidTargetChoice(command->revision, candidateRevision, command->index, candidateHandles.size())) {
                        finish("候補が変わりました。一覧を更新してください。"); return;
                    }
                    chosen = candidateHandles[command->index].get();
                } else {
                    RE::NiPointer<RE::TESObjectREFR> ref;
                    if (command->action == TargetAction::Console) { ref = RE::Console::GetSelectedRef(); }
                    else if (auto* crosshair = RE::CrosshairPickData::GetSingleton()) { ref = crosshair->GetActiveTarget().get(); }
                    if (ref) { chosen.reset(ref->As<RE::Actor>()); }
                }
                if (!Eligible(chosen.get(), player)) {
                    finish("対象を取得できません。近くの人型NPCを選ぶか、一覧を更新してください。"); return;
                }
                const bool npc = chosen.get() != player;
                const auto handle = chosen->GetHandle();
                const auto id = chosen->GetFormID();
                const char* displayName = chosen->GetDisplayFullName();
                const std::string name = displayName && *displayName ? displayName : "(NPC)";
                {
                    std::scoped_lock lock(mutex);
                    if (targetWorld != world || !session.Stop(command->epoch)) {
                        if (targetWorld == world) { targetView.targetBusy = false; }
                        return;
                    }
                    targetHandle = npc ? handle : RE::ActorHandle{};
                    DisarmBackgroundLight();
                    targetView.npcTarget = npc;
                    targetView.targetName = npc ? name : "";
                    targetView.targetFormID = npc ? id : 0;
                    targetView.targetBusy = false;
                    targetView.targetNotice = "対象を変更しました。設定を保持して消灯しました。撮影ライトを開始してください。";
                    status = "対象を変更しました。設定を保持して消灯しました。撮影ライトを開始してください。";
                    statusImportant = true;
                }
                Clear();
                basis.reset();
                cellID = 0;
                playerCellID = 0;
            }

            void Pump()
            {
                dirty.exchange(false);
                ProcessTargetCommand();
                const auto request = Request();
                const auto persistent = PersistentRequest();
                const auto effectSettings = EffectRequest();
                const auto background = BackgroundRequest();
                auto screenRequest = ScreenPlacementRequestCopy();
                const bool persistentRequested = persistent.featureEnabled && persistent.enabled;
                if (request.epoch != appliedEpoch) {
                    Clear();
                    basis.reset();
                    cellID = 0;
                    playerCellID = 0;
                    appliedEpoch = request.epoch;
                }
                if (screenRequest.revision != appliedScreenPlacementRevision) {
                    screenPlacementWorldPosition.reset();
                    appliedScreenPlacementRevision = screenRequest.revision;
                }
                if (!request.ready || request.blocked) {
                    Clear();
                    SetPersistentState(false, persistentRequested, false);
                    return;
                }
                if (!Current(request.epoch)) { Clear(); return; }
                auto* ui = RE::UI::GetSingleton();
                auto* player = RE::PlayerCharacter::GetSingleton();
                if (!ui || ui->IsMenuOpen(RE::MainMenu::MENU_NAME) || ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) {
                    if (request.running) { Halt(request.epoch, "画面遷移で停止しました。撮影場所で開始してください。"); }
                    else { Clear(); }
                    SetPersistentState(false, persistentRequested, false);
                    return;
                }
                auto* currentScene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0];
                if (!player || !currentScene || !Eligible(player, player)) {
                    if (request.running) { Halt(request.epoch, "対象・カメラを取得できません。ロード完了後、三人称かフリーカメラで開始してください。"); }
                    else { Clear(); }
                    SetPersistentState(false, persistentRequested && persistent.intensity > 0.0F, false);
                    return;
                }
                auto* playerCell = player->GetParentCell();
                if (!playerCell || !playerCell->IsAttached()) {
                    if (request.running) { Halt(request.epoch, "場所の移動で停止しました。必要な場所で再開してください。"); }
                    else { Clear(); }
                    SetPersistentState(false, persistentRequested && persistent.intensity > 0.0F, false);
                    return;
                }
                const bool rendererChanged = scene && scene.get() != currentScene;
                const bool playerCellChanged = playerCellID && playerCellID != playerCell->GetFormID();
                if (rendererChanged || playerCellChanged) {
                    if (request.running) {
                        Halt(request.epoch, "場所の移動で停止しました。必要な場所で再開してください。");
                        SetPersistentState(false, persistentRequested && persistent.intensity > 0.0F, false);
                        return;
                    }
                    Clear();
                    basis.reset();
                    cellID = 0;
                }
                playerCellID = playerCell->GetFormID();

                bool npc;
                { std::scoped_lock lock(mutex); npc = targetView.npcTarget; }
                RE::NiPointer<RE::Actor> actor = request.running ?
                    (npc ? targetHandle.get() : RE::NiPointer<RE::Actor>{player}) : RE::NiPointer<RE::Actor>{};
                if (request.running && !Eligible(actor.get(), player)) {
                    Halt(request.epoch, "撮影対象を読み込めないため停止しました。対象を選び直してください。");
                    SetPersistentState(false, persistentRequested && persistent.intensity > 0.0F, false);
                    return;
                }
                auto* cell = actor ? actor->GetParentCell() : nullptr;
                RE::NiPointer<RE::NiAVObject> root;
                if (actor) { root.reset(actor->Get3D(false)); }
                RE::NiPointer<RE::NiAVObject> playerRoot{player->Get3D(false)};
                auto* camera = RE::PlayerCamera::GetSingleton();
                RE::NiPointer<RE::NiNode> cameraRoot = camera ? camera->cameraRoot : nullptr;
                if (request.running && (!cell || !cell->IsAttached() || !root || !cameraRoot)) {
                    Halt(request.epoch, "対象・カメラを取得できません。ロード完了後、三人称かフリーカメラで開始してください。");
                    SetPersistentState(false, persistentRequested && persistent.intensity > 0.0F, false);
                    return;
                }
                if (request.running && cellID && cellID != cell->GetFormID()) {
                    Halt(request.epoch, "場所の移動で停止しました。必要な場所で再開してください。");
                    SetPersistentState(false, persistentRequested && persistent.intensity > 0.0F, false);
                    return;
                }
                if (request.running) { cellID = cell->GetFormID(); }
                const auto cameraPosition = cameraRoot ? std::optional{Vec(cameraRoot->world.translate)} : std::nullopt;
                LightVector anchor{};
                if (request.running) {
                    anchor = Anchor(actor.get(), root.get());
                    if (!basis || appliedAlignment != request.alignment) {
                        basis = cameraPosition ? MakeCameraBasis(anchor, *cameraPosition) : std::nullopt;
                        appliedAlignment = request.alignment;
                        if (!basis) {
                            Halt(request.epoch, "正面を判定できません。カメラを対象から少し離して開始してください。");
                            SetPersistentState(false, persistentRequested && persistent.intensity > 0.0F, false);
                            return;
                        }
                        logger::info("Captured camera basis; anchor={}, cell={:08X}",
                            positionFallback ? "position+1.2m" : headFallback ? "head" : "chest", cellID);
                    }
                }
                if (request.running && screenRequest.enabled) {
                    auto* worldCamera = PlayerWorldCamera(cameraRoot.get());
                    RE::NiPoint3 rayOrigin{};
                    RE::NiPoint3 rayDirection{};
                    RE::NiPoint3 centreRayOrigin{};
                    RE::NiPoint3 centreRayDirection{};
                    const bool validViewport = std::isfinite(screenRequest.x) && std::isfinite(screenRequest.y) &&
                        std::isfinite(screenRequest.width) && std::isfinite(screenRequest.height) &&
                        screenRequest.width >= 2.0F && screenRequest.height >= 2.0F;
                    const bool rayReady = validViewport && worldCamera &&
                        worldCamera->WindowPointToRay(
                        static_cast<std::int32_t>(std::lround(screenRequest.x)),
                        static_cast<std::int32_t>(std::lround(screenRequest.y)), rayOrigin, rayDirection,
                        screenRequest.width, screenRequest.height) &&
                        worldCamera->WindowPointToRay(
                        static_cast<std::int32_t>(std::lround(screenRequest.width * 0.5F)),
                        static_cast<std::int32_t>(std::lround(screenRequest.height * 0.5F)),
                        centreRayOrigin, centreRayDirection, screenRequest.width, screenRequest.height);
                    if (rayReady) {
                        screenPlacementWorldPosition = ScreenPlacementPosition(Vec(rayOrigin), Vec(rayDirection),
                            Vec(centreRayOrigin), Vec(centreRayDirection), anchor,
                            screenRequest.light.distance);
                    } else {
                        screenPlacementWorldPosition.reset();
                    }
                    if (screenRequest.confirmRequested) {
                        std::scoped_lock lock(mutex);
                        if (screenPlacement.revision == screenRequest.revision) {
                            screenPlacement.positioning = false;
                            screenPlacement.confirmRequested = false;
                            screenRequest = screenPlacement;
                        }
                    }
                }
                if (request.running) { UpdateEffects(effectSettings, cell, anchor, *basis); }
                else { ClearEffects(); }
                // Hold the scene even with all slots OFF; scene replacement must still disarm.
                if (!scene) { scene.reset(currentScene); }
                std::optional<LightVector> facePosition;
                if (request.running && LightSession::ShouldIlluminateFace(request)) {
                    if (auto* head = root->GetObjectByName(RE::BSFixedString("NPC Head [Head]"))) {
                        const auto& face = request.lights.face;
                        if (face.basis == FaceLightBasis::Head) {
                            // Read the current animated head transform on the existing game-thread task.
                            // Never retain the bone pointer or write to the actor/skeleton.
                            facePosition = HeadFaceLightPosition(Vec(head->world.translate),
                                Vec(head->world.rotate * RE::NiPoint3{0, 1, 0}),
                                Vec(head->world.rotate * RE::NiPoint3{0, 0, 1}), face.heightOffset);
                        } else if (cameraPosition) {
                            facePosition = FaceLightPosition(Vec(head->world.translate), *cameraPosition, face.heightOffset);
                        }
                    }
                }

                const bool photoFaceOwnsPlayer = persistentRequested && request.running && !npc &&
                    LightSession::ShouldIlluminateFace(request);
                std::optional<LightVector> persistentFacePosition;
                if (persistentRequested && persistent.intensity > 0.0F && !photoFaceOwnsPlayer && playerRoot) {
                    if (auto* head = playerRoot->GetObjectByName(RE::BSFixedString("NPC Head [Head]"))) {
                        persistentFacePosition = HeadFaceLightPosition(Vec(head->world.translate),
                            Vec(head->world.rotate * RE::NiPoint3{0, 1, 0}),
                            Vec(head->world.rotate * RE::NiPoint3{0, 0, 1}), persistent.heightOffset);
                    }
                }

                const std::size_t manualActive = ActiveManualLightCount(request);
                if (ScreenPlacementMustSwitchOff(screenRequest.enabled, manualActive)) {
                    bool switchedOff = false;
                    {
                        std::scoped_lock lock(mutex);
                        if (screenPlacement.revision == screenRequest.revision && screenPlacement.enabled) {
                            screenPlacement.enabled = false;
                            screenPlacement.positioning = false;
                            screenPlacement.confirmRequested = false;
                            ++screenPlacement.revision;
                            screenRequest = screenPlacement;
                            switchedOff = true;
                        }
                    }
                    if (switchedOff) {
                        screenPlacementWaiting.store(false);
                        logger::info("Screen-placement light switched off because all three regular lights are active; settings retained");
                    }
                }
                const auto backgroundPosition = BackgroundLightRequested(request, background) && basis ?
                    BackgroundLightPosition(Vec(actor->GetPosition()), *basis, background) : std::nullopt;
                const auto settingsFor = [&](std::size_t slot) -> std::optional<LightSettings> {
                    if (slot == kScreenPlacementRuntimeSlot) { return screenRequest.light; }
                    if (slot == kBackgroundRuntimeSlot) { return BackgroundSpotlightSettings(background); }
                    if (slot != kPersistentFaceRuntimeSlot) { return RuntimeSettings(request.lights, slot); }
                    LightSettings light;
                    light.placed = true;
                    light.enabled = persistentRequested;
                    light.intensity = persistent.intensity;
                    light.range = persistent.range;
                    light.customTint = persistent.tint;
                    light.castsShadow = false;
                    light.shadowProjection = ShadowProjection::Omni;
                    return light;
                };
                const auto wantsSlot = [&](std::size_t slot) {
                    if (slot == kBackgroundRuntimeSlot) { return backgroundPosition.has_value(); }
                    if (slot == kScreenPlacementRuntimeSlot) {
                        return request.running && screenRequest.enabled && manualActive < kManualLightCount &&
                            screenPlacementWorldPosition.has_value();
                    }
                    if (slot == kPersistentFaceRuntimeSlot) {
                        return persistentRequested && persistent.intensity > 0.0F && !photoFaceOwnsPlayer &&
                            persistentFacePosition.has_value();
                    }
                    return request.running && LightSession::ShouldIlluminateRuntime(request, slot) &&
                        (slot != kFaceRuntimeSlot || facePosition.has_value());
                };
                // Retire removed/retyped-shadow registrations first, across the whole scene.
                // A 3 -> 2 light preset cannot retain the third light while creating replacements.
                for (std::size_t slot = 0; slot < lights.size(); ++slot) {
                    const auto& owned = lights[slot];
                    const auto settings = settingsFor(slot);
                    if (!settings || !wantsSlot(slot) ||
                        (owned.registration && owned.registeredSettings != LightRegistrationSettings::From(*settings))) {
                        ClearSlot(slot);
                    }
                }
                std::size_t active = 0, shadowed = 0;
                for (std::size_t slot = 0; slot < lights.size(); ++slot) {
                    if (!Current(request.epoch)) { Clear(); return; }
                    if (!wantsSlot(slot)) { continue; }
                    const auto settings = settingsFor(slot);
                    if (!settings) {
                        if (request.running) { Halt(request.epoch, "光源設定が無効なため停止しました。"); }
                        return;
                    }
                    const auto& light = *settings;
                    const auto tint = RuntimeTint(light);
                    if (!tint) {
                        if (request.running) { Halt(request.epoch, "光源の色設定が無効なため全灯を停止しました。"); }
                        return;
                    }
                    auto& owned = lights[slot];
                    const auto position = slot == kPersistentFaceRuntimeSlot ? persistentFacePosition :
                        slot == kFaceRuntimeSlot ? facePosition :
                        slot == kScreenPlacementRuntimeSlot ? screenPlacementWorldPosition :
                        slot == kBackgroundRuntimeSlot ? backgroundPosition :
                        LightPosition(anchor, *basis, light);
                    if (!position) {
                        if (request.running) { Halt(request.epoch, "配置座標が無効なため停止しました。"); }
                        return;
                    }
                    if (!Current(request.epoch)) { Clear(); return; }
                    const auto desiredSettings = LightRegistrationSettings::From(light);
                    std::optional<SpotlightBasis> aim;
                    if (desiredSettings.spot) {
                        if (slot == kBackgroundRuntimeSlot) {
                            aim = AimBackgroundSpotlight(*basis);
                        } else if (slot == kScreenPlacementRuntimeSlot) {
                            aim = AimScreenPlacementSpotlight(*position, anchor, light);
                        } else {
                            aim = AimPlacedSpotlight(*position, anchor, *basis, light);
                        }
                    }
                    if (desiredSettings.spot && !aim) {
                        if (slot == kBackgroundRuntimeSlot) { FailBackgroundLight(request.epoch, background); continue; }
                        Halt(request.epoch, "スポットの向きを計算できないため停止しました。");
                        return;
                    }
                    if (!owned.point) {
                        owned.point.reset(RE::NiPointLight::Create());
                        if (!owned.point) {
                            if (slot == kBackgroundRuntimeSlot) { FailBackgroundLight(request.epoch, background); continue; }
                            if (request.running) { Halt(request.epoch, "光源を作成できませんでした。"); }
                            return;
                        }
                        owned.point->name = RE::BSFixedString(slot == kFaceRuntimeSlot ? "ScreenshotLightingAssistant:Face" :
                            slot == kPersistentFaceRuntimeSlot ? "ScreenshotLightingAssistant:PersistentFace" :
                            slot == kScreenPlacementRuntimeSlot ? "ScreenshotLightingAssistant:ScreenPlacement" :
                            slot == kBackgroundRuntimeSlot ? "ScreenshotLightingAssistant:Background" :
                            std::format("ScreenshotLightingAssistant:Light{}", slot + 1));
                        // Deliberately NOT attached to actor/cell 3D and NOT a TESObjectREFR.
                        // The manager owns this transient light; only the renderer registers it.
                        ownsLight.store(true);
                    }
                    const float radius = light.range * kUnitsPerMetre;
                    auto& data = owned.point->GetLightRuntimeData();
                    data.ambient = { 0.0F, 0.0F, 0.0F };
                    data.diffuse = { tint->red, tint->green, tint->blue };
                    if (owned.appliedType != light.type) {
                        logger::info("Light {} tint type={} diffuse=({:.2f},{:.2f},{:.2f})",
                            slot + 1, light.type, tint->red, tint->green, tint->blue);
                        owned.appliedType = light.type;
                    }
                    data.radius = { radius, radius, radius };
                    data.fade = light.intensity;
                    owned.point->SetLightAttenuation(radius);
                    owned.point->local.translate = { position->x, position->y, position->z };
                    owned.point->local.rotate = RE::NiMatrix3{};
                    if (aim) {
                        // Explicit columns: NiMatrix3's three-vector constructor takes ROWS.
                        auto& m = owned.point->local.rotate.entry;
                        m[0][0] = aim->forward.x; m[1][0] = aim->forward.y; m[2][0] = aim->forward.z;
                        m[0][1] = aim->up.x;      m[1][1] = aim->up.y;      m[2][1] = aim->up.z;
                        m[0][2] = aim->right.x;   m[1][2] = aim->right.y;   m[2][2] = aim->right.z;
                    }
                    RE::NiUpdateData update{};
                    owned.point->Update(update);
                    owned.point->SetAppCulled(false);
                    if (!owned.registration) {
                        RE::ShadowSceneNode::LIGHT_CREATE_PARAMS params{};
                        params.dynamic = true;
                        params.shadowLight = desiredSettings.shadow;
                        params.affectLand = true;
                        params.affectWater = slot != kBackgroundRuntimeSlot;
                        params.neverFades = true;
                        params.fov = desiredSettings.fov;
                        params.falloff = desiredSettings.falloff;
                        params.nearDistance = desiredSettings.nearDistance;
                        params.depthBias = desiredSettings.depthBias;
                        owned.registration.reset(scene->AddLight(owned.point.get(), params));
                        if (!owned.registration) {
                            if (slot == kBackgroundRuntimeSlot) { FailBackgroundLight(request.epoch, background); continue; }
                            if (request.running) { Halt(request.epoch, "描画側への光源登録に失敗しました。"); }
                            return;
                        }
                        // Use the engine's type-query interface, never reinterpret an unknown light.
                        bool correctKind = owned.registration->IsShadowLight() == desiredSettings.shadow;
                        if (correctKind && desiredSettings.shadow) {
                            auto* shadow = static_cast<RE::BSShadowLight*>(owned.registration.get());
                            correctKind = desiredSettings.spot ? shadow->GetIsFrustumLight() : shadow->GetIsOmniLight();
                        }
                        if (!correctKind) {
                            logger::error("Renderer returned unexpected light kind (shadow={}, spot={})", desiredSettings.shadow, desiredSettings.spot);
                            if (slot == kBackgroundRuntimeSlot) { FailBackgroundLight(request.epoch, background); continue; }
                            if (request.running) { Halt(request.epoch, "要求と異なる種類の光源が返されたため停止しました。ログを確認してください。"); }
                            return;
                        }
                        owned.registeredSettings = desiredSettings;
                        logger::info("Light {} verified kind: {}; fov={:.3f}, falloff={:.2f}",
                            slot + 1, !desiredSettings.shadow ? "shadowless" : desiredSettings.spot ? "shadow spotlight" : "shadow omni",
                            params.fov, params.falloff);
                        if (aim) {
                            logger::info("Light {} spotlight direction=({:.3f},{:.3f},{:.3f})",
                                slot + 1, aim->forward.x, aim->forward.y, aim->forward.z);
                        }
                        logger::info("Registered transient Light {} (shadow={}, depthBias={:.2f}, nearDistance={:.1f}), position=({:.1f},{:.1f},{:.1f}), radius={:.1f}, intensity={:.2f}, distance={:.2f}m, height={:.2f}m",
                            slot + 1, desiredSettings.shadow, desiredSettings.depthBias, params.nearDistance,
                            position->x, position->y, position->z, radius, light.intensity,
                            light.distance, light.heightOffset);
                    }
                    if (!Current(request.epoch)) { Clear(); return; }
                    if (slot == kBackgroundRuntimeSlot) { backgroundLightActive.store(true); }
                    if (slot < kManualLightCount || slot == kScreenPlacementRuntimeSlot) {
                        ++active;
                        if (desiredSettings.shadow) { ++shadowed; }
                    }
                }
                if (!Current(request.epoch)) { Clear(); return; }
                const bool faceActive = static_cast<bool>(lights[kFaceRuntimeSlot].registration);
                const bool persistentActive = photoFaceOwnsPlayer ? faceActive :
                    static_cast<bool>(lights[kPersistentFaceRuntimeSlot].registration);
                const bool placedScreenActive = static_cast<bool>(lights[kScreenPlacementRuntimeSlot].registration);
                screenPlacementActive.store(placedScreenActive);
                screenPlacementWaiting.store(screenRequest.enabled && request.running && !placedScreenActive &&
                    manualActive >= kManualLightCount);
                SetPersistentState(persistentActive,
                    persistentRequested && persistent.intensity > 0.0F && !persistentActive,
                    photoFaceOwnsPlayer);
                if (!request.running) {
                    std::scoped_lock lock(mutex);
                    if (session.Get().epoch == request.epoch && status == "停止処理待ち : 設定・履歴は保持されています。") {
                        status = "停止しました。ライト設定・履歴は保持されています。";
                    }
                    return;
                }
                const char* faceStatus = !request.lights.face.enabled ? "OFF" : request.lights.face.intensity == 0.0F ? "強さ0" :
                    faceActive ? "ON" : "待機（頭・向き・カメラを確認）";
                const char* anchorStatus = positionFallback ? "3灯基準は足元＋1.2m（代替）" : headFallback ? "3灯基準は頭（代替）" : "3灯基準は胸";
                constexpr const char* statusFormat = "実ライト動作中 : {}/3灯（影付き{}灯） / フェイス {} / {}";
                const Localization::Message message{
                    Localization::Fmt(statusFormat, active, shadowed, faceStatus, anchorStatus),
                    Localization::Fmt(Localization::Tr(statusFormat, Localization::Language::English), active, shadowed,
                        Localization::Tr(faceStatus, Localization::Language::English), Localization::Tr(anchorStatus, Localization::Language::English))};
                const bool faceWaiting = request.lights.face.enabled && request.lights.face.intensity > 0.0F && !faceActive;
                Report(request.epoch, message, positionFallback || headFallback || faceWaiting);
            }

            RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* event,
                RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
            {
                if (!event) { return RE::BSEventNotifyControl::kContinue; }
                if (event->menuName == RE::MainMenu::MENU_NAME || event->menuName == RE::LoadingMenu::MENU_NAME) {
                    {
                        std::scoped_lock lock(mutex);
                        if (event->menuName == RE::MainMenu::MENU_NAME) { mainMenu = event->opening; }
                        else { loadingMenu = event->opening; }
                        if (event->opening) { toolWindowModifiers.Reset(); }
                        session.Block(mainMenu || loadingMenu);
                        if (event->opening) {
                            DisarmBackgroundLight();
                            ResetTargetView();
                        }
                        status = "画面遷移で停止しました。自動再点灯はしません。";
                        statusImportant = true;
                    }
                    dirty.store(true);
                }
                return RE::BSEventNotifyControl::kContinue;
            }

            RE::BSEventNotifyControl ProcessEvent(RE::InputEvent* const* events,
                RE::BSTEventSource<RE::InputEvent*>*) override
            {
                for (auto* event = events ? *events : nullptr; event; event = event->next) {
                    if (event->GetEventType() != RE::INPUT_EVENT_TYPE::kButton) { continue; }
                    const auto* button = event->AsButtonEvent();
                    if (!button) { continue; }
                    const auto device = event->GetDevice();
                    const auto code = button->GetIDCode();

                    if (device == RE::INPUT_DEVICE::kKeyboard) {
                        if (button->IsDown() && CapturePersistentHotkey(code)) {
                            return RE::BSEventNotifyControl::kContinue;
                        }
                        if (HandleToolWindowKeyboardEvent(code, button->IsPressed(), button->IsDown())) {
                            continue;
                        }
                        if (!button->IsDown()) { continue; }
                        bool changed{};
                        {
                            std::scoped_lock lock(mutex);
                            if (persistentFace.featureEnabled && persistentFace.hotkey != kNoPersistentFaceHotkey &&
                                code == persistentFace.hotkey && session.Get().ready && !session.Get().blocked) {
                                auto* ui = RE::UI::GetSingleton();
                                if (ui && !ui->GameIsPaused() && !ui->IsMenuOpen(RE::Console::MENU_NAME)) {
                                    persistentFace.enabled = !persistentFace.enabled;
                                    changed = true;
                                }
                            }
                        }
                        if (changed) {
                            persistentSaveRevision.fetch_add(1);
                            dirty.store(true);
                        }
                        continue;
                    }

                    if (device != RE::INPUT_DEVICE::kGamepad) { continue; }
                    if (button->IsDown() && CapturePersistentGamepadHotkey(code)) {
                        return RE::BSEventNotifyControl::kContinue;
                    }
                    bool changed{};
                    {
                        std::scoped_lock lock(mutex);
                        if (persistentFace.gamepadHotkey == kNoPersistentFaceHotkey ||
                            code != persistentFace.gamepadHotkey) { continue; }

                        // Crossing the threshold consumes this hold even while paused.
                        // Releasing (or a new IsDown event) rearms it, preventing a
                        // pause-menu hold from toggling unexpectedly after unpausing.
                        if (!persistentGamepadHold.Update(button->IsPressed(), button->HeldDuration())) { continue; }
                        if (persistentFace.featureEnabled && session.Get().ready && !session.Get().blocked) {
                            auto* ui = RE::UI::GetSingleton();
                            if (ui && !ui->GameIsPaused() && !ui->IsMenuOpen(RE::Console::MENU_NAME)) {
                                persistentFace.enabled = !persistentFace.enabled;
                                changed = true;
                            }
                        }
                    }
                    if (changed) {
                        persistentSaveRevision.fetch_add(1);
                        dirty.store(true);
                    }
                }
                return RE::BSEventNotifyControl::kContinue;
            }
        };
    }

    void Initialize()
    {
        auto& runtime = Runtime::Get();
        if (runtime.initialized) { return; }
        runtime.initialized = true;
        if (auto* ui = RE::UI::GetSingleton()) {
            ui->AddEventSink<RE::MenuOpenCloseEvent>(&runtime);
        }
        if (auto* input = RE::BSInputDeviceManager::GetSingleton()) {
            input->AddEventSink<RE::InputEvent*>(&runtime);
            std::scoped_lock lock(runtime.mutex);
            runtime.persistentHotkeyName = runtime.ResolveHotkeyName(
                RE::INPUT_DEVICE::kKeyboard, runtime.persistentFace.hotkey);
            runtime.persistentGamepadHotkeyName = runtime.ResolveHotkeyName(
                RE::INPUT_DEVICE::kGamepad, runtime.persistentFace.gamepadHotkey);
            runtime.toolWindowHotkeyName = runtime.ResolveToolWindowHotkeyName(runtime.toolWindowHotkey);
        } else {
            logger::warn("Input manager unavailable; persistent face-light hotkeys were not registered");
        }
        SetGameReady(true);
        // Worker touches only owned request state. Engine reads/writes are game tasks.
        // Never self-requeue inside AddTask: SKSE drains until empty in the same frame.
        std::thread([] {
            auto& rt = Runtime::Get();
            auto observedSaveRevision = rt.persistentSaveRevision.load();
            auto savedRevision = observedSaveRevision;
            auto persistentChangedAt = std::chrono::steady_clock::now();
            auto observedToolWindowRevision = rt.toolWindowSaveRevision.load();
            auto savedToolWindowRevision = observedToolWindowRevision;
            auto toolWindowChangedAt = std::chrono::steady_clock::now();
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(33));
                const auto revision = rt.persistentSaveRevision.load();
                if (revision != observedSaveRevision) {
                    observedSaveRevision = revision;
                    persistentChangedAt = std::chrono::steady_clock::now();
                }
                // Sliders submit every UI frame. Debounce disk writes while preserving
                // immediate in-game updates and save once the gesture settles.
                if (revision != savedRevision &&
                    std::chrono::steady_clock::now() - persistentChangedAt >= std::chrono::milliseconds(250)) {
                    rt.SavePersistentConfiguration();
                    savedRevision = revision;
                }
                const auto toolWindowRevision = rt.toolWindowSaveRevision.load();
                if (toolWindowRevision != observedToolWindowRevision) {
                    observedToolWindowRevision = toolWindowRevision;
                    toolWindowChangedAt = std::chrono::steady_clock::now();
                }
                if (toolWindowRevision != savedToolWindowRevision &&
                    std::chrono::steady_clock::now() - toolWindowChangedAt >= std::chrono::milliseconds(250)) {
                    rt.SaveToolWindowHotkeyConfiguration();
                    savedToolWindowRevision = toolWindowRevision;
                }
                if (!rt.dirty.load() && !rt.ownsLight.load() && !rt.ownsEffect.load() &&
                    !rt.Request().running && !rt.PersistentRequested()) { continue; }
                if (rt.queued.exchange(true)) { continue; }
                SKSE::GetTaskInterface()->AddTask([] {
                    auto& state = Runtime::Get();
                    try { state.Pump(); }
                    catch (const std::exception& error) {
                        logger::error("Light task failed: {}", error.what());
                        state.Halt(state.Read().session.epoch, "光源処理エラーで停止しました。ログを確認してください。");
                    }
                    state.queued.store(false);
                });
            }
        }).detach();
        logger::info("Lighting runtime initialized; persistent player face light uses file settings and no cosave records");
    }

    void ConfigurePersistentStorage(const std::filesystem::path& path)
    {
        auto& runtime = Runtime::Get();
        PersistentFaceSettings settings;
        std::string error;
        const bool loaded = LoadPersistentFaceSettings(path, settings, error);
        {
            std::scoped_lock lock(runtime.mutex);
            runtime.persistentFacePath = path;
            if (loaded) { runtime.persistentFace = settings; }
            runtime.persistentFaceError = std::move(error);
            runtime.persistentHotkeyName = runtime.persistentFace.hotkey == kNoPersistentFaceHotkey ?
                "未設定" : std::format("Keyboard 0x{:02X}", runtime.persistentFace.hotkey);
            runtime.persistentGamepadHotkeyName = runtime.persistentFace.gamepadHotkey == kNoPersistentFaceHotkey ?
                "未設定" : std::format("Gamepad 0x{:04X}", runtime.persistentFace.gamepadHotkey);
        }
        runtime.dirty.store(true);
        logger::info("Persistent face-light settings: {}", loaded ? "loaded/defaulted" : "invalid file preserved");
    }

    void ConfigureToolWindowHotkeyStorage(const std::filesystem::path& path)
    {
        auto& runtime = Runtime::Get();
        ToolWindowHotkeySettings settings;
        std::string error;
        const bool loaded = LoadToolWindowHotkeySettings(path, settings, error);
        {
            std::scoped_lock lock(runtime.mutex);
            runtime.toolWindowHotkeyPath = path;
            if (loaded) { runtime.toolWindowHotkey = settings; }
            runtime.toolWindowHotkeyError = std::move(error);
            runtime.toolWindowHotkeyName = runtime.ResolveToolWindowHotkeyName(runtime.toolWindowHotkey);
        }
        logger::info("Tool-window hotkey settings: {}; scan={:#04x}, virtual key={:#04x}, modifiers={}",
            loaded ? "loaded/defaulted" : "invalid file preserved", settings.key,
            ToolWindowVirtualKeyFromScanCode(settings.key), settings.modifiers);
    }

    void SetGameReady(bool ready)
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            runtime.session.SetReady(ready);
            runtime.DisarmBackgroundLight();
            runtime.screenPlacement.positioning = false;
            runtime.screenPlacement.confirmRequested = false;
            ++runtime.screenPlacement.revision;
            runtime.ResetTargetView();
            runtime.status = ready ? "停止中 : 撮影場所で撮影ライトを開始してください。" : "ロード待機中 : 実ライトを停止しています。";
            runtime.statusImportant = !ready;
        }
        runtime.dirty.store(true);
        logger::info("Game lifecycle reset (ready={}); previous request tokens invalidated", ready);
    }
    void RequestTarget(std::uint64_t epoch, TargetAction action, std::uint64_t revision, std::size_t index)
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            const auto& state = runtime.session.Get();
            if (state.epoch != epoch || !state.ready || state.blocked || runtime.targetView.targetBusy) { return; }
            runtime.targetCommand = Runtime::TargetCommand{epoch, action, revision, index};
            runtime.targetView.targetBusy = true;
            runtime.targetView.targetNotice.clear();
        }
        runtime.dirty.store(true);
    }
    View GetView() { return Runtime::Get().Read(); }
    void Start(std::uint64_t epoch, const Scene& lights)
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            if (!runtime.session.Start(epoch, lights)) { return; }
            runtime.status = "開始待ち : ゲーム側の処理を待っています。";
            runtime.statusImportant = false;
        }
        runtime.dirty.store(true);
    }
    void Stop(std::uint64_t epoch)
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            if (!runtime.session.Stop(epoch)) { return; }
            runtime.DisarmBackgroundLight();
            runtime.screenPlacement.positioning = false;
            runtime.screenPlacement.confirmRequested = false;
            ++runtime.screenPlacement.revision;
            runtime.status = "停止処理待ち : 設定・履歴は保持されています。";
            runtime.statusImportant = false;
        }
        runtime.dirty.store(true);
    }
    void Align(std::uint64_t epoch)
    {
        auto& runtime = Runtime::Get();
        std::scoped_lock lock(runtime.mutex);
        runtime.session.Align(epoch);
    }
    void Submit(std::uint64_t epoch, const Scene& lights)
    {
        auto& runtime = Runtime::Get();
        std::scoped_lock lock(runtime.mutex);
        runtime.session.Submit(epoch, lights);
    }

    void SetPersistentFaceEnabled(bool enabled)
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            if (runtime.persistentFace.enabled == enabled) { return; }
            runtime.persistentFace.enabled = enabled;
        }
        runtime.persistentSaveRevision.fetch_add(1);
        runtime.dirty.store(true);
    }

    void SetPhotoEffectSettings(const PhotoEffectSettings& settings)
    {
        if (!ValidPhotoEffectSettings(settings)) { return; }
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            if (runtime.photoEffect == settings) { return; }
            runtime.photoEffect = settings;
        }
        runtime.dirty.store(true);
    }

    void SetBackgroundLightSettings(std::uint64_t epoch, const BackgroundLightSettings& settings)
    {
        if (!ValidBackgroundLightSettings(settings)) { return; }
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            const auto& state = runtime.session.Get();
            if (state.epoch != epoch || state.blocked || (settings.enabled && !state.running)) { return; }
            if (runtime.backgroundLight == settings) { return; }
            runtime.backgroundLight = settings;
            runtime.backgroundLightFailed = false;
        }
        runtime.dirty.store(true);
    }

    bool BeginScreenPlacement(const LightSettings& settings)
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            const auto& session = runtime.session.Get();
            if (!session.ready || session.blocked || !session.running ||
                ActiveManualLightCount(session) >= kManualLightCount) {
                return false;
            }
            const auto light = ScreenPlacementLightForBegin(settings,
                runtime.screenPlacement.settingsRemembered ?
                    std::optional(runtime.screenPlacement.light) : std::nullopt);
            if (!ValidScreenPlacementLightSettings(light)) { return false; }
            runtime.screenPlacement.enabled = true;
            runtime.screenPlacement.positioning = true;
            runtime.screenPlacement.confirmRequested = false;
            runtime.screenPlacement.settingsRemembered = true;
            if (!runtime.screenPlacement.positionRemembered) {
                runtime.screenPlacement.normalizedX = 0.5F;
                runtime.screenPlacement.normalizedY = 0.5F;
            }
            runtime.screenPlacement.light = light;
            ++runtime.screenPlacement.revision;
        }
        runtime.screenPlacementActive.store(false);
        runtime.screenPlacementWaiting.store(false);
        runtime.dirty.store(true);
        return true;
    }

    void UpdateScreenPlacement(float x, float y, float width, float height)
    {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height) ||
            width < 2.0F || height < 2.0F) {
            return;
        }
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            if (!runtime.screenPlacement.enabled || !runtime.screenPlacement.positioning) { return; }
            runtime.screenPlacement.x = std::clamp(x, 0.0F, width - 1.0F);
            runtime.screenPlacement.y = std::clamp(y, 0.0F, height - 1.0F);
            runtime.screenPlacement.width = width;
            runtime.screenPlacement.height = height;
            runtime.screenPlacement.normalizedX = runtime.screenPlacement.x / (width - 1.0F);
            runtime.screenPlacement.normalizedY = runtime.screenPlacement.y / (height - 1.0F);
            runtime.screenPlacement.positionRemembered = true;
        }
        runtime.dirty.store(true);
    }

    void SyncScreenPlacementViewport(float width, float height)
    {
        if (!std::isfinite(width) || !std::isfinite(height) || width < 2.0F || height < 2.0F) {
            return;
        }
        auto& runtime = Runtime::Get();
        bool changed = false;
        {
            std::scoped_lock lock(runtime.mutex);
            if (!runtime.screenPlacement.settingsRemembered ||
                !runtime.screenPlacement.positionRemembered) {
                return;
            }
            const float x = runtime.screenPlacement.normalizedX * (width - 1.0F);
            const float y = runtime.screenPlacement.normalizedY * (height - 1.0F);
            changed = runtime.screenPlacement.x != x || runtime.screenPlacement.y != y ||
                runtime.screenPlacement.width != width || runtime.screenPlacement.height != height;
            if (!changed) { return; }
            runtime.screenPlacement.x = x;
            runtime.screenPlacement.y = y;
            runtime.screenPlacement.width = width;
            runtime.screenPlacement.height = height;
        }
        runtime.dirty.store(true);
    }

    void AdjustScreenPlacementDistance(float wheel, bool fast)
    {
        if (!std::isfinite(wheel) || wheel == 0.0F) { return; }
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            if (!runtime.screenPlacement.enabled || !runtime.screenPlacement.positioning) { return; }
            const float adjusted = ScreenPlacementDistanceAfterWheel(
                runtime.screenPlacement.light.distance, wheel, fast);
            if (adjusted == runtime.screenPlacement.light.distance) { return; }
            runtime.screenPlacement.light.distance = adjusted;
        }
        // The worker pump owns the NiPointLight mutation. UI input only updates
        // the value request and wakes that existing game-thread path.
        runtime.dirty.store(true);
    }

    void SetScreenPlacementSettings(const LightSettings& settings)
    {
        const auto normalized = NormalizeScreenPlacementLightSettings(settings);
        if (!ValidScreenPlacementLightSettings(normalized)) { return; }
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            if (!runtime.screenPlacement.settingsRemembered ||
                runtime.screenPlacement.light == normalized) {
                return;
            }
            runtime.screenPlacement.light = normalized;
        }
        // The existing worker/game-thread pump applies the value snapshot to the
        // owned NiPointLight. The menu callback never mutates the scene graph.
        runtime.dirty.store(true);
    }

    bool SetScreenPlacementEnabled(bool enabled)
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            if (!runtime.screenPlacement.settingsRemembered ||
                !runtime.screenPlacement.positionRemembered) {
                return false;
            }
            const auto& session = runtime.session.Get();
            if (enabled && session.running && ActiveManualLightCount(session) >= kManualLightCount) {
                return false;
            }
            if (runtime.screenPlacement.enabled == enabled &&
                !runtime.screenPlacement.positioning) {
                return true;
            }
            runtime.screenPlacement.enabled = enabled;
            runtime.screenPlacement.positioning = false;
            runtime.screenPlacement.confirmRequested = false;
            ++runtime.screenPlacement.revision;
        }
        runtime.screenPlacementActive.store(false);
        runtime.screenPlacementWaiting.store(false);
        runtime.dirty.store(true);
        return true;
    }

    void RemoveScreenPlacement()
    {
        ApplyScreenPlacementPreset(std::nullopt);
    }

    void ConfirmScreenPlacement()
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            if (!runtime.screenPlacement.enabled || !runtime.screenPlacement.positioning) { return; }
            runtime.screenPlacement.confirmRequested = true;
        }
        runtime.dirty.store(true);
    }

    void DisableScreenPlacement()
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            if (!runtime.screenPlacement.enabled && !runtime.screenPlacement.positioning) { return; }
            runtime.screenPlacement.enabled = false;
            runtime.screenPlacement.positioning = false;
            runtime.screenPlacement.confirmRequested = false;
            ++runtime.screenPlacement.revision;
        }
        runtime.screenPlacementActive.store(false);
        runtime.screenPlacementWaiting.store(false);
        runtime.dirty.store(true);
    }

    std::optional<ScreenPlacementSettings> GetScreenPlacementPreset()
    {
        auto& runtime = Runtime::Get();
        std::scoped_lock lock(runtime.mutex);
        if (!runtime.screenPlacement.settingsRemembered ||
            !runtime.screenPlacement.positionRemembered) {
            return std::nullopt;
        }
        ScreenPlacementSettings settings;
        settings.enabled = runtime.screenPlacement.enabled;
        settings.normalizedX = runtime.screenPlacement.normalizedX;
        settings.normalizedY = runtime.screenPlacement.normalizedY;
        settings.light = runtime.screenPlacement.light;
        return ValidScreenPlacementSettings(settings) ? std::optional{settings} : std::nullopt;
    }

    void ApplyScreenPlacementPreset(const std::optional<ScreenPlacementSettings>& settings)
    {
        if (settings && !ValidScreenPlacementSettings(*settings)) { return; }
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            runtime.screenPlacement.positioning = false;
            runtime.screenPlacement.confirmRequested = false;
            if (settings) {
                runtime.screenPlacement.enabled = settings->enabled;
                runtime.screenPlacement.settingsRemembered = true;
                runtime.screenPlacement.positionRemembered = true;
                runtime.screenPlacement.normalizedX = settings->normalizedX;
                runtime.screenPlacement.normalizedY = settings->normalizedY;
                runtime.screenPlacement.x = settings->normalizedX *
                    std::max(0.0F, runtime.screenPlacement.width - 1.0F);
                runtime.screenPlacement.y = settings->normalizedY *
                    std::max(0.0F, runtime.screenPlacement.height - 1.0F);
                runtime.screenPlacement.light = settings->light;
            } else {
                runtime.screenPlacement.enabled = false;
                runtime.screenPlacement.settingsRemembered = false;
                runtime.screenPlacement.positionRemembered = false;
                runtime.screenPlacement.normalizedX = 0.5F;
                runtime.screenPlacement.normalizedY = 0.5F;
                runtime.screenPlacement.light = {};
            }
            ++runtime.screenPlacement.revision;
        }
        runtime.screenPlacementActive.store(false);
        runtime.screenPlacementWaiting.store(false);
        runtime.dirty.store(true);
    }

    void SetPersistentFaceSettings(const PersistentFaceSettings& settings)
    {
        auto normalized = settings;
        normalized.basis = FaceLightBasis::Head;
        if (!ValidPersistentFaceSettings(normalized)) { return; }
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            if (runtime.persistentFace == normalized) { return; }
            runtime.persistentFace = normalized;
        }
        runtime.persistentSaveRevision.fetch_add(1);
        runtime.dirty.store(true);
    }

    void BeginPersistentHotkeyCapture()
    {
        auto& runtime = Runtime::Get();
        std::scoped_lock lock(runtime.mutex);
        runtime.persistentHotkeyCapture = true;
        runtime.persistentGamepadCapture = false;
    }

    void BeginPersistentGamepadCapture()
    {
        auto& runtime = Runtime::Get();
        std::scoped_lock lock(runtime.mutex);
        runtime.persistentHotkeyCapture = false;
        runtime.persistentGamepadCapture = true;
    }

    void CancelPersistentHotkeyCapture()
    {
        auto& runtime = Runtime::Get();
        std::scoped_lock lock(runtime.mutex);
        runtime.persistentHotkeyCapture = false;
        runtime.persistentGamepadCapture = false;
    }

    void ClearPersistentHotkey()
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            runtime.persistentHotkeyCapture = false;
            runtime.persistentGamepadCapture = false;
            runtime.persistentFace.hotkey = kNoPersistentFaceHotkey;
            runtime.persistentHotkeyName = "未設定";
        }
        runtime.persistentSaveRevision.fetch_add(1);
    }

    void ClearPersistentGamepadHotkey()
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            runtime.persistentHotkeyCapture = false;
            runtime.persistentGamepadCapture = false;
            runtime.persistentFace.gamepadHotkey = kNoPersistentFaceHotkey;
            runtime.persistentGamepadHotkeyName = "未設定";
            runtime.persistentGamepadHold.Reset();
        }
        runtime.persistentSaveRevision.fetch_add(1);
    }

    bool CapturePersistentHotkey(std::uint32_t code)
    {
        auto& runtime = Runtime::Get();
        bool assigned{};
        {
            std::scoped_lock lock(runtime.mutex);
            if (!runtime.persistentHotkeyCapture && !runtime.persistentGamepadCapture) { return false; }
            if (code == static_cast<std::uint32_t>(RE::BSKeyboardDevice::Key::kEscape)) {
                runtime.persistentHotkeyCapture = false;
                runtime.persistentGamepadCapture = false;
                return true;
            }
            if (!runtime.persistentHotkeyCapture) { return false; }
            if (code == kNoPersistentFaceHotkey || code > kMaximumKeyboardScanCode) {
                return true;
            }
            runtime.persistentHotkeyCapture = false;
            runtime.persistentFace.hotkey = code;
            runtime.persistentHotkeyName = runtime.ResolveHotkeyName(RE::INPUT_DEVICE::kKeyboard, code);
            assigned = true;
        }
        if (assigned) {
            runtime.persistentSaveRevision.fetch_add(1);
            runtime.dirty.store(true);
        }
        return true;
    }

    bool CapturePersistentGamepadHotkey(std::uint32_t code)
    {
        auto& runtime = Runtime::Get();
        bool assigned{};
        {
            std::scoped_lock lock(runtime.mutex);
            if (!runtime.persistentGamepadCapture) { return false; }
            if (!ValidPersistentGamepadHotkey(code) || code == kNoPersistentFaceHotkey) { return true; }
            runtime.persistentGamepadCapture = false;
            runtime.persistentFace.gamepadHotkey = code;
            runtime.persistentGamepadHotkeyName = runtime.ResolveHotkeyName(RE::INPUT_DEVICE::kGamepad, code);
            runtime.persistentGamepadHold.Reset();
            assigned = true;
        }
        if (assigned) {
            runtime.persistentSaveRevision.fetch_add(1);
            runtime.dirty.store(true);
        }
        return true;
    }

    void BeginToolWindowHotkeyCapture()
    {
        auto& runtime = Runtime::Get();
        std::scoped_lock lock(runtime.mutex);
        runtime.toolWindowHotkeyCapture = true;
        runtime.toolWindowModifiers.Reset();
        runtime.persistentHotkeyCapture = false;
        runtime.persistentGamepadCapture = false;
    }

    void CancelToolWindowHotkeyCapture()
    {
        auto& runtime = Runtime::Get();
        std::scoped_lock lock(runtime.mutex);
        runtime.toolWindowHotkeyCapture = false;
        runtime.toolWindowModifiers.Reset();
    }

    void ClearToolWindowHotkey()
    {
        auto& runtime = Runtime::Get();
        {
            std::scoped_lock lock(runtime.mutex);
            runtime.toolWindowHotkeyCapture = false;
            runtime.toolWindowModifiers.Reset();
            runtime.toolWindowHotkey = {};
            runtime.toolWindowKeyDown = false;
            runtime.toolWindowHotkeyName = "未設定";
        }
        runtime.toolWindowSaveRevision.fetch_add(1);
    }

    bool HandleToolWindowKeyboardEvent(std::uint32_t code, bool pressed, bool initialDown)
    {
        auto& runtime = Runtime::Get();
        bool save{};
        bool toggle{};
        bool consumed{};
        {
            std::scoped_lock lock(runtime.mutex);
            if (runtime.toolWindowModifiers.Update(code, pressed)) {
                return runtime.toolWindowHotkeyCapture;
            }
            if (runtime.toolWindowHotkeyCapture) {
                consumed = true;
                if (!initialDown) { return true; }
                if (code == static_cast<std::uint32_t>(RE::BSKeyboardDevice::Key::kEscape)) {
                    runtime.toolWindowHotkeyCapture = false;
                    runtime.toolWindowModifiers.Reset();
                    return true;
                }
                ToolWindowHotkeySettings candidate{code, runtime.toolWindowModifiers.Mask()};
                if (code != kNoToolWindowHotkey && ValidToolWindowHotkeySettings(candidate)) {
                    runtime.toolWindowHotkey = candidate;
                    runtime.toolWindowKeyDown = true;
                    runtime.toolWindowHotkeyName = runtime.ResolveToolWindowHotkeyName(candidate);
                    runtime.toolWindowHotkeyCapture = false;
                    runtime.toolWindowModifiers.Reset();
                    save = true;
                }
            } else if (code == runtime.toolWindowHotkey.key && !pressed) {
                runtime.toolWindowKeyDown = false;
            } else if (ToolWindowHotkeyMatches(runtime.toolWindowHotkey, code,
                    runtime.toolWindowModifiers.Mask(), initialDown)) {
                const auto state = runtime.session.Get();
                auto* ui = RE::UI::GetSingleton();
                if (state.ready && !state.blocked && !runtime.mainMenu && !runtime.loadingMenu && ui &&
                    !ui->IsMenuOpen(RE::Console::MENU_NAME)) {
                    toggle = !runtime.toolWindowKeyDown;
                    runtime.toolWindowKeyDown = true;
                    consumed = true;
                }
            }
        }
        if (save) { runtime.toolWindowSaveRevision.fetch_add(1); }
        if (toggle) {
            runtime.toolWindowToggleRequested.store(true);
            logger::info("Tool-window shortcut accepted via game input");
        }
        return consumed;
    }

    void PollToolWindowHotkey(bool menuTextInput)
    {
        auto& runtime = Runtime::Get();
        const bool photoModeActive = PhotoModeIsActive();
        ToolWindowHotkeySettings settings;
        {
            std::scoped_lock lock(runtime.mutex);
            if (!photoModeActive && runtime.photoModeToolWindowFallbackActive) {
                // Photo Mode can swallow modifier-release events.
                runtime.toolWindowModifiers.Reset();
            }
            runtime.photoModeToolWindowFallbackActive = photoModeActive;
            settings = runtime.toolWindowHotkey;
        }

        const bool foreground = GameProcessOwnsForegroundWindow();
        const auto virtualKey = settings.key != kNoToolWindowHotkey ?
            ToolWindowVirtualKeyFromScanCode(settings.key) : 0;
        const bool poll = virtualKey != 0 && (photoModeActive || settings.key == kToolWindowColonScanCode);
        const bool keyDown = foreground && poll && (GetAsyncKeyState(static_cast<int>(virtualKey)) & 0x8000) != 0;
        const auto modifiers = keyDown ? AsyncToolWindowModifierMask() : 0;
        bool toggle{};
        {
            std::scoped_lock lock(runtime.mutex);
            if (settings != runtime.toolWindowHotkey) { return; }
            if (!keyDown) {
                // Outside a supported polling path, use game release events.
                if (poll || !foreground) { runtime.toolWindowKeyDown = false; }
                return;
            }
            if (!poll || runtime.toolWindowKeyDown) { return; }
            runtime.toolWindowKeyDown = true;
            if (runtime.toolWindowHotkeyCapture || runtime.persistentHotkeyCapture || menuTextInput ||
                !ToolWindowHotkeyMatches(settings, settings.key, modifiers, true)) {
                return;
            }
            const auto state = runtime.session.Get();
            auto* ui = RE::UI::GetSingleton();
            if (state.ready && !state.blocked && !runtime.mainMenu && !runtime.loadingMenu && ui &&
                !ui->IsMenuOpen(RE::Console::MENU_NAME)) {
                toggle = true;
            }
        }
        if (toggle) {
            runtime.toolWindowToggleRequested.store(true);
            logger::info("Tool-window shortcut accepted via Windows key state (Photo Mode={})", photoModeActive);
        }
    }

    bool ConsumeToolWindowToggleRequest()
    {
        return Runtime::Get().toolWindowToggleRequested.exchange(false);
    }
}
