#pragma once

// The environment is part of each signed message. Never use a downloaded URL
// or shared Windows profile to select a different licensing service.
#ifdef WATCHMAN_PRODUCTION
#define WATCHMAN_SCOPE "watchman-production"
#define WATCHMAN_HOST L"watchman-production.rayhankhan138.workers.dev"
#define WATCHMAN_PROFILE L"Software\\Dhoni Labs\\Watchman\\ActivationProduction"
#else
#define WATCHMAN_SCOPE "watchman-staging"
#define WATCHMAN_HOST L"watchman-staging.rayhankhan138.workers.dev"
#ifdef WATCHMAN_CHECKOUT_REHEARSAL
// Keep earlier staging activations intact while testing a new buyer's flow.
#define WATCHMAN_PROFILE L"Software\\Dhoni Labs\\Watchman\\CheckoutRehearsal16"
#else
#define WATCHMAN_PROFILE L"Software\\Dhoni Labs\\Watchman\\ActivationStaging"
#endif
#endif
