#include "Modules/ModuleManager.h"

/**
 * The module. Cloth is the engine's own Chaos cloth on standard clothing assets (Docs/SECONDARY_MOTION.md 6.4): this
 * plugin registers no clothing simulation of its own; it gives the garments' Chaos cloth the body's colliders and the
 * tissue's motion as external collisions (UMwhSecondaryComponent::AddClothWearer).
 */
IMPLEMENT_MODULE(FDefaultModuleImpl, MwhSecondary);
