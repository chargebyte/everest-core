// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <AcSessionConfigurationStore.hpp>

namespace module {
namespace {

types::evse_manager::ACChargingSessionConfiguration make_configuration(bool isod20, bool isod2, bool fake_dc) {
    types::evse_manager::ACChargingSessionConfiguration configuration;
    configuration.allow_isod20 = isod20;
    configuration.allow_isod2 = isod2;
    configuration.ac_with_soc = fake_dc;
    return configuration;
}

TEST(AcSessionConfigurationStoreTest, UsesTheLongestMatchingMacPrefix) {
    AcSessionConfigurationStore store(make_configuration(true, true, false));

    auto oui_configuration = make_configuration(false, false, true);
    oui_configuration.mac_filter = std::vector<std::string>{"AA:BB:CC"};
    ASSERT_TRUE(store.set(oui_configuration));

    auto full_mac_configuration = make_configuration(true, false, false);
    full_mac_configuration.mac_filter = std::vector<std::string>{"AA:BB:CC:11:22:33"};
    ASSERT_TRUE(store.set(full_mac_configuration));

    EXPECT_TRUE(store.get("aa:bb:cc:11:22:33").configuration.allow_isod20);
    EXPECT_FALSE(store.get("aa:bb:cc:11:22:33").configuration.ac_with_soc);
    EXPECT_TRUE(store.get("AA:BB:CC:44:55:66").configuration.ac_with_soc);
    EXPECT_TRUE(store.get("DD:EE:FF:11:22:33").manifest_default);
}

TEST(AcSessionConfigurationStoreTest, RejectsInvalidMacFiltersWithoutChangingExistingRules) {
    AcSessionConfigurationStore store(make_configuration(true, true, false));

    auto valid_configuration = make_configuration(false, true, false);
    valid_configuration.mac_filter = std::vector<std::string>{"AA:BB:CC"};
    ASSERT_TRUE(store.set(valid_configuration));

    auto invalid_configuration = make_configuration(true, false, true);
    invalid_configuration.mac_filter = std::vector<std::string>{"11:22:33", "not-a-mac"};
    EXPECT_FALSE(store.set(invalid_configuration));
    EXPECT_TRUE(store.get("AA:BB:CC:11:22:33").configuration.allow_isod2);
    EXPECT_FALSE(store.get("AA:BB:CC:11:22:33").configuration.ac_with_soc);
}

TEST(AcSessionConfigurationStoreTest, AcceptsSupportedMacSeparatorForms) {
    for (const auto& mac : {"aa-bb-cc", "AABBCC112233", "AA:BB-CC", "A:ABB:CC"}) {
        AcSessionConfigurationStore store(make_configuration(true, true, false));
        auto configuration = make_configuration(false, true, false);
        configuration.mac_filter = std::vector<std::string>{mac};
        EXPECT_TRUE(store.set(configuration)) << mac;
    }
}

TEST(AcSessionConfigurationStoreTest, RejectsMacValuesWithUnsupportedDigitCounts) {
    for (const auto& mac : {"", "AABBCCDD", "not-a-mac"}) {
        AcSessionConfigurationStore store(make_configuration(true, true, false));
        auto configuration = make_configuration(false, true, false);
        configuration.mac_filter = std::vector<std::string>{mac};
        EXPECT_FALSE(store.set(configuration)) << mac;
    }
}

TEST(AcSessionConfigurationStoreTest, RequiresSlacForMacSpecificPolicies) {
    auto configuration = make_configuration(false, false, false);
    configuration.mac_filter = std::vector<std::string>{"AA:BB:CC"};
    EXPECT_FALSE(AcSessionConfigurationStore::mac_filter_supported(configuration, false));
    EXPECT_TRUE(AcSessionConfigurationStore::mac_filter_supported(configuration, true));

    configuration.mac_filter.reset();
    EXPECT_TRUE(AcSessionConfigurationStore::mac_filter_supported(configuration, false));
}

TEST(AcSessionConfigurationStoreTest, EmptyMacPolicyKeepsHlcForNegotiation) {
    AcSessionConfigurationStore store(make_configuration(false, false, false));
    const auto empty_protocols = store.protocols_for(store.get_default(), false);
    EXPECT_FALSE(store.requires_hlc(store.get_default(), "", empty_protocols, true));

    auto mac_policy = make_configuration(false, false, false);
    mac_policy.mac_filter = std::vector<std::string>{"AA:BB:CC"};
    ASSERT_TRUE(store.set(mac_policy));
    EXPECT_TRUE(store.requires_hlc(store.get_default(), "", empty_protocols, true));
    EXPECT_FALSE(store.requires_hlc(store.get_default(), "", empty_protocols, false));

    const auto matched = store.get("AA:BB:CC:11:22:33");
    EXPECT_TRUE(store.is_mac_only(matched, "AA:BB:CC:11:22:33", empty_protocols));
    EXPECT_TRUE(store.requires_hlc(matched, "AA:BB:CC:11:22:33", empty_protocols, false));
    const auto unmatched = store.get("DD:EE:FF:11:22:33");
    EXPECT_FALSE(store.is_mac_only(unmatched, "DD:EE:FF:11:22:33", empty_protocols));
    EXPECT_FALSE(store.requires_hlc(unmatched, "DD:EE:FF:11:22:33", empty_protocols, false));
}

TEST(AcSessionConfigurationStoreTest, FakeDcPolicyChangeDoesNotReinitializeWithoutARealModeChange) {
    EXPECT_FALSE(AcSessionConfigurationStore::requires_session_reinit(false, true, false, false, true));
    EXPECT_FALSE(AcSessionConfigurationStore::requires_session_reinit(true, true, false, false, true));
    EXPECT_TRUE(AcSessionConfigurationStore::requires_session_reinit(true, true, true, false, true));
    EXPECT_TRUE(AcSessionConfigurationStore::requires_session_reinit(false, true, true, false, true));
    EXPECT_FALSE(AcSessionConfigurationStore::requires_session_reinit(false, true, true, true, true));
    EXPECT_TRUE(AcSessionConfigurationStore::requires_session_reinit(true, true, false, false, false));
    EXPECT_FALSE(AcSessionConfigurationStore::requires_session_reinit(false, true, false, false, false));
    EXPECT_TRUE(AcSessionConfigurationStore::requires_session_reinit(false, false, false, false, true));
    EXPECT_FALSE(AcSessionConfigurationStore::requires_session_reinit(false, false, true, false, true));
}

TEST(AcSessionConfigurationStoreTest, RejectsUnsupportedProtocolPolicyWithoutChangingDefault) {
    AcSessionConfigurationStore store(make_configuration(false, true, false));
    types::iso15118::SupportedAppProtocols available;
    available.app_protocols = {types::iso15118::SupportedAppProtocol::ISO15118D2};
    store.set_available_protocols(available);

    EXPECT_FALSE(store.set(make_configuration(true, false, false)));
    EXPECT_TRUE(store.get_default().configuration.allow_isod2);
    EXPECT_FALSE(store.get_default().configuration.allow_isod20);
}

TEST(AcSessionConfigurationStoreTest, EnforcesMinimumReinitDurations) {
    AcSessionConfigurationStore store(make_configuration(true, true, false));

    auto invalid_reinit = make_configuration(true, true, false);
    invalid_reinit.reinit_configuration = types::evse_manager::ReinitConfiguration{};
    invalid_reinit.reinit_configuration->duration = 99;
    EXPECT_FALSE(store.set(invalid_reinit));

    auto invalid_phase_switch = make_configuration(true, true, false);
    types::evse_manager::PhaseSwitchConfiguration phase_switch;
    phase_switch.reinit_configuration.duration = 99;
    invalid_phase_switch.phase_switch_configuration = phase_switch;
    EXPECT_FALSE(store.set(invalid_phase_switch));

    auto valid = make_configuration(true, true, false);
    valid.reinit_configuration = types::evse_manager::ReinitConfiguration{};
    valid.reinit_configuration->duration = 100;
    ASSERT_TRUE(store.set(valid));
    EXPECT_EQ(store.get_default().configuration.reinit_configuration->duration, 100);
}

TEST(AcSessionConfigurationStoreTest, FakeDcExcludesIso20AndAddsDin) {
    AcSessionConfigurationStore store(make_configuration(true, true, false));
    auto policy = make_configuration(true, false, true);
    ASSERT_TRUE(store.set(policy));

    const auto protocols = store.protocols_for(store.get(""));
    ASSERT_EQ(protocols.app_protocols.size(), 1);
    EXPECT_EQ(protocols.app_protocols[0], types::iso15118::SupportedAppProtocol::DIN70121);
}

TEST(AcSessionConfigurationStoreTest, FakeDcCanAlsoOfferIso2WhenConfigured) {
    AcSessionConfigurationStore store(make_configuration(false, true, false));
    auto policy = make_configuration(true, true, true);
    ASSERT_TRUE(store.set(policy));

    const auto protocols = store.protocols_for(store.get(""));
    ASSERT_EQ(protocols.app_protocols.size(), 2);
    EXPECT_EQ(protocols.app_protocols[0], types::iso15118::SupportedAppProtocol::ISO15118D2);
    EXPECT_EQ(protocols.app_protocols[1], types::iso15118::SupportedAppProtocol::DIN70121);
}

TEST(AcSessionConfigurationStoreTest, ManifestDefaultPreservesOnlyHlcCapabilitiesThatAreAvailable) {
    AcSessionConfigurationStore store(make_configuration(true, true, true));
    types::iso15118::SupportedAppProtocols available;
    available.app_protocols = {types::iso15118::SupportedAppProtocol::ISO15118D20,
                               types::iso15118::SupportedAppProtocol::ISO15118D2,
                               types::iso15118::SupportedAppProtocol::DIN70121};
    store.set_available_protocols(available);

    const auto protocols = store.protocols_for(store.get(""));
    ASSERT_EQ(protocols.app_protocols.size(), 2);
    EXPECT_EQ(protocols.app_protocols[0], types::iso15118::SupportedAppProtocol::ISO15118D2);
    EXPECT_EQ(protocols.app_protocols[1], types::iso15118::SupportedAppProtocol::DIN70121);
}

TEST(AcSessionConfigurationStoreTest, ManifestFakeDcOffersIso2WithoutEnablingAcHlc) {
    AcSessionConfigurationStore store(make_configuration(false, false, true));
    types::iso15118::SupportedAppProtocols available;
    available.app_protocols = {types::iso15118::SupportedAppProtocol::ISO15118D20,
                               types::iso15118::SupportedAppProtocol::ISO15118D2,
                               types::iso15118::SupportedAppProtocol::DIN70121};
    store.set_available_protocols(available);

    const auto policy = store.get_default();
    EXPECT_TRUE(store.protocols_for(policy, false).app_protocols.empty());
    const auto fake_dc_protocols = store.protocols_for(policy, true);
    ASSERT_EQ(fake_dc_protocols.app_protocols.size(), 2);
    EXPECT_EQ(fake_dc_protocols.app_protocols[0], types::iso15118::SupportedAppProtocol::ISO15118D2);
    EXPECT_EQ(fake_dc_protocols.app_protocols[1], types::iso15118::SupportedAppProtocol::DIN70121);
}

TEST(AcSessionConfigurationStoreTest, ExplicitFakeDcPolicyCanExcludeIso2) {
    AcSessionConfigurationStore store(make_configuration(false, false, true));
    types::iso15118::SupportedAppProtocols available;
    available.app_protocols = {types::iso15118::SupportedAppProtocol::ISO15118D2,
                               types::iso15118::SupportedAppProtocol::DIN70121};
    store.set_available_protocols(available);
    ASSERT_TRUE(store.set(make_configuration(false, false, true)));
    const auto protocols = store.protocols_for(store.get_default(), true);
    ASSERT_EQ(protocols.app_protocols.size(), 1);
    EXPECT_EQ(protocols.app_protocols[0], types::iso15118::SupportedAppProtocol::DIN70121);
    auto mac_policy = make_configuration(false, false, true);
    mac_policy.mac_filter = std::vector<std::string>{"AA:BB:CC"};
    ASSERT_TRUE(store.set(mac_policy));
    EXPECT_EQ(store.protocols_for(store.get("AA:BB:CC:11:22:33"), true).app_protocols, protocols.app_protocols);
}

TEST(AcSessionConfigurationStoreTest, ManifestFakeDcOffersOnlyAvailableProtocols) {
    AcSessionConfigurationStore store(make_configuration(false, false, true));
    types::iso15118::SupportedAppProtocols available;
    const auto policy = store.get_default();
    for (const auto protocol :
         {types::iso15118::SupportedAppProtocol::ISO15118D2, types::iso15118::SupportedAppProtocol::DIN70121}) {
        available.app_protocols = {protocol};
        store.set_available_protocols(available);
        EXPECT_EQ(store.protocols_for(policy, true).app_protocols, available.app_protocols);
    }
    available.app_protocols.clear();
    store.set_available_protocols(available);
    EXPECT_TRUE(store.protocols_for(policy, true).app_protocols.empty());
}

TEST(AcSessionConfigurationStoreTest, ManifestFakeDcOffersBothProtocolsUntilCapabilitiesAreKnown) {
    AcSessionConfigurationStore store(make_configuration(false, false, true));
    const auto protocols = store.protocols_for(store.get_default(), true);
    ASSERT_EQ(protocols.app_protocols.size(), 2);
    EXPECT_EQ(protocols.app_protocols[0], types::iso15118::SupportedAppProtocol::ISO15118D2);
    EXPECT_EQ(protocols.app_protocols[1], types::iso15118::SupportedAppProtocol::DIN70121);
}

TEST(AcSessionConfigurationStoreTest, DoesNotRequestProtocolsTheHlcDoesNotSupport) {
    AcSessionConfigurationStore store(make_configuration(true, true, true));
    types::iso15118::SupportedAppProtocols available;
    available.app_protocols = {types::iso15118::SupportedAppProtocol::ISO15118D20};
    store.set_available_protocols(available);

    auto configuration = make_configuration(true, true, true);
    EXPECT_FALSE(store.set(configuration));
    const auto policy = store.get("");
    const auto fake_dc_protocols = store.protocols_for(policy);
    const auto ac_protocols = store.protocols_for(policy, false);

    EXPECT_TRUE(fake_dc_protocols.app_protocols.empty());
    ASSERT_EQ(ac_protocols.app_protocols.size(), 1);
    EXPECT_EQ(ac_protocols.app_protocols.front(), types::iso15118::SupportedAppProtocol::ISO15118D20);
}

TEST(AcSessionConfigurationStoreTest, RemovesOnlyTheSpecifiedRuleAndFallsBack) {
    AcSessionConfigurationStore store([] {
        types::evse_manager::ACChargingSessionConfiguration cfg{};
        cfg.allow_isod20 = true;
        cfg.allow_isod2 = true;
        cfg.ac_with_soc = false;
        return cfg;
    }());
    types::evse_manager::ACChargingSessionConfiguration cfg{};
    cfg.allow_isod20 = false;
    cfg.allow_isod2 = true;
    cfg.ac_with_soc = false;
    cfg.mac_filter = std::vector<std::string>{"AA:BB:CC", "11:22:33:44:55:66"};
    ASSERT_TRUE(store.set(cfg));
    cfg.ac_with_soc = true;
    cfg.mac_filter = std::vector<std::string>{"AA:BB:CC:11:22:33"};
    ASSERT_TRUE(store.set(cfg));
    EXPECT_FALSE(store.remove("bad"));
    EXPECT_FALSE(store.remove("00:11:22"));
    EXPECT_TRUE(store.get("AA:BB:CC:11:22:33").configuration.ac_with_soc);
    EXPECT_TRUE(store.remove("aa-bb-cc-11-22-33"));
    EXPECT_FALSE(store.get("AA:BB:CC:11:22:33").configuration.ac_with_soc);
    EXPECT_FALSE(store.get("AA:BB:CC:11:22:33").manifest_default);
    EXPECT_TRUE(store.remove("aa:bb:cc"));
    EXPECT_TRUE(store.get("AA:BB:CC:11:22:33").manifest_default);
    EXPECT_FALSE(store.get("11:22:33:44:55:66").manifest_default);
    EXPECT_FALSE(store.remove("aa:bb:cc"));
    EXPECT_TRUE(store.remove("11:22:33:44:55:66"));
    EXPECT_FALSE(store.has_mac_rules());
}

} // namespace
} // namespace module
