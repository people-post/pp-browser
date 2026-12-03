# Initiation billing and payment promises: codecs, stores, lifecycle, and their system-control
# families (projects/pricing/).
pp_browser_add_lib_library(pp_lib_pricing
  SOURCES
    InitiationBillingCodec.cpp
    InitiationBillingStore.cpp
    InitiationPricing.cpp
    PaymentPromiseAvoid.cpp
    PaymentPromiseCodec.cpp
    PaymentPromiseInbound.cpp
    PaymentPromiseLifecycle.cpp
    PaymentPromiseStore.cpp
    PaymentPromiseWireCodec.cpp
    PricingControlFamilies.cpp
  PUBLIC_LIBS
    pp_core_people_types
    pp_delivery_common
    pp_core_error
    pp_core_crypto)

if(PP_BROWSER_BUILD_TESTS)
  add_subdirectory(tests)
endif()
