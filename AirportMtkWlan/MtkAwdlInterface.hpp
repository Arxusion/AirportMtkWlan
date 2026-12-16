// Tahoe AWDL interface for registration and host-side configuration.
#pragma once
#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL) && __IO80211_TARGET == __MAC_26_0
#include <Airport/macOS26/IO80211AWDLProtocol.h>
#include <Airport/macOS26/IOSkywalkQueueFactories.h>
#include "MtkAwdlConfiguration.hpp"
#include "MtkAwdlNeighbors.hpp"
#include <HAL/MtkAwdlAnnouncement.hpp>
#include <HAL/MtkLLWTxAudit.hpp>
#include <HAL/MtkAwdlPeerCache.hpp>
#include <HAL/MtkAwdlUnicastMI.hpp>
#include <HAL/MtkLLWSetup.hpp>
#include <HAL/MtkAwdlPeerIdentity.hpp>
#include <HAL/MtkAwdlData.hpp>
#include <HAL/Awdl/AWDLPeerSchedule.hpp>
#include <IOKit/IOTimerEventSource.h>

struct ieee80211com;
class AirportItlwm;
class MtkLLWInterface;

class MtkAWDLInterface final : public IO80211AWDLProtocol {
    OSDeclareDefaultStructors(MtkAWDLInterface)
public:
    bool prepareConfiguration(const ieee80211com &, const MtkAwdl::PeerIdentity &);
    IOReturn initializeNetwork(IO80211Controller *, IOWorkLoop *, const ether_addr &);
    void observeAction(IO80211Controller *, mbuf_t, uint32_t channel, int32_t rssi);
    IOReturn enableIPv6(AirportItlwm *);
    void observeData(mbuf_t, uint32_t, bool batch = false, uint64_t rxTimeUS = 0);
    void flushRxBatch();
    void stopLLW();
    void onTxCompleted(AirportItlwm *);
    void scheduleDataPump(bool channelChanged = false);
    void radioChanged(AirportItlwm *);
    void publishCompletions(AirportItlwm *);
    bool didTerminate(IOService *, IOOptionBits, bool *) override;
    void stop(IOService *) override;
    void free() override;
    IOReturn setMacAddress(ether_addr &) override;

#define MTK_AWDL_DIAGNOSTIC(method, type) \
    IOReturn method(type *) override { return record(#method); }
    IOReturn getSSID(apple80211_ssid_data *) override;
    IOReturn getCHANNEL(apple80211_channel_data *) override;
    IOReturn getBSSID(apple80211_bssid_data *) override;
    IOReturn getSTATE(apple80211_state_data *) override;
    IOReturn getAWDL_SYNC_PARAMS(apple80211_awdl_sync_params *) override;
    IOReturn getAWDL_SYNC_ENABLED(apple80211_awdl_sync_enabled *) override;
    IOReturn getAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(apple80211_awdl_extension_state_machine_parameter *) override;
    IOReturn getAWDL_ELECTION_ID(apple80211_awdl_election_id *) override;
    IOReturn getAWDL_ELECTION_METRIC(apple80211_awdl_election_metric *) override;
    IOReturn getAWDL_SYNCHRONIZATION_CHANNEL_SEQUENCE(apple80211_awdl_sync_channel_sequence *) override;
    IOReturn getPEER_CACHE_MAXIMUM_SIZE(apple80211_peer_cache_maximum_size *) override;
    IOReturn getAWDL_MASTER_CHANNEL(apple80211_awdl_master_channel *) override;
    IOReturn getAWDL_SYNC_STATE(apple80211_awdl_sync_state *) override;
    IOReturn getAWDL_ELECTION_RSSI_THRESHOLDS(apple80211_awdl_election_rssi_thresholds *) override;
    IOReturn getAWDL_PRESENCE_MODE(apple80211_awdl_presence_mode *) override;
    IOReturn getAWDL_ELECTION_PARAMS(apple80211_awdl_election_params *) override;
    MTK_AWDL_DIAGNOSTIC(getAWDL_DEVICE_CAPABILITIES, apple80211_awdl_device_capabilities)
    IOReturn getAWDL_SECONDARY_MASTER_CHANNEL(apple80211_awdl_secondary_master_channel *) override;
    IOReturn getAWDL_AF_TX_MODE(apple80211_awdl_af_tx_mode *) override;
    IOReturn getAWDL_MIN_RATE(apple80211_awdl_min_rate *) override;
    MTK_AWDL_DIAGNOSTIC(getAWDL_ENCRYPTION_TYPE, apple80211_encrypt)
    MTK_AWDL_DIAGNOSTIC(getAWDL_TXCAL_PERIOD, apple80211_awdl_txcal_period)
    MTK_AWDL_DIAGNOSTIC(getAWDL_DEV_STATS, apple80211_awdl_dev_stats)
    MTK_AWDL_DIAGNOSTIC(getAWDL_DFSP_CONFIG, apple80211_awdl_dfsp_config)
    MTK_AWDL_DIAGNOSTIC(getAWDL_CCA, apple80211_awdl_cca)
    IOReturn getAWDL_AF_SECONDARY_PAYLOAD_CAPABILITIES(apple80211_awdl_cap *) override;
    IOReturn getLLW_PARAMS(apple80211_llw_params *) override;
    MTK_AWDL_DIAGNOSTIC(setSSID, apple80211_ssid_data)
    MTK_AWDL_DIAGNOSTIC(setCHANNEL, apple80211_channel_data)
    IOReturn setAWDL_SYNC_PARAMS(apple80211_awdl_sync_params *) override;
    IOReturn setAWDL_SYNC_ENABLED(apple80211_awdl_sync_enabled *) override;
    IOReturn setAWDL_EXTENSION_STATE_MACHINE_PARAMETERS(apple80211_awdl_extension_state_machine_parameter *) override;
    IOReturn setAWDL_ELECTION_ID(apple80211_awdl_election_id *) override;
    IOReturn setAWDL_BSSID(apple80211_awdl_bssid *) override;
    IOReturn setAWDL_ELECTION_METRIC(apple80211_awdl_election_metric *) override;
    IOReturn setAWDL_SYNCHRONIZATION_CHANNEL_SEQUENCE(apple80211_awdl_sync_channel_sequence *) override;
    IOReturn setAWDL_MASTER_CHANNEL(apple80211_awdl_master_channel *) override;
    IOReturn setAWDL_SYNC_STATE(apple80211_awdl_sync_state *) override;
    IOReturn setAWDL_ELECTION_RSSI_THRESHOLDS(apple80211_awdl_election_rssi_thresholds *) override;
    IOReturn setAWDL_PRESENCE_MODE(apple80211_awdl_presence_mode *) override;
    IOReturn setPEER_CACHE_CONTROL(apple80211_peer_cache_control *) override;
    IOReturn setAWDL_OOB_REQUEST(apple80211_awdl_oob_request *) override;
    IOReturn setAWDL_SYNC_FRAME_TEMPLATE(apple80211_awdl_sync_frame_template *) override;
    IOReturn setAWDL_ELECTION_PARAMS(apple80211_awdl_election_params *) override;
    IOReturn setAWDL_PEER_TRAFFIC_REGISTRATION(apple80211_awdl_peer_traffic_registration *) override;
    IOReturn setAWDL_SECONDARY_MASTER_CHANNEL(apple80211_awdl_secondary_master_channel *) override;
    IOReturn setAWDL_AF_TX_MODE(apple80211_awdl_af_tx_mode *) override;
    IOReturn setAWDL_MIN_RATE(apple80211_awdl_min_rate *) override;
    MTK_AWDL_DIAGNOSTIC(setAWDL_ENCRYPTION_KEYS, apple80211_key)
    MTK_AWDL_DIAGNOSTIC(setAWDL_ENCRYPTION_TYPE, apple80211_encrypt)
    IOReturn setAWDL_OOB_AUTO_REQUEST(apple80211_awdl_oob_request *) override;
    MTK_AWDL_DIAGNOSTIC(setAWDL_TXCAL_PERIOD, apple80211_awdl_txcal_period)
    MTK_AWDL_DIAGNOSTIC(setAWDL_AWDL_ADVERTISERS, awdl_peer_advert_add)
    MTK_AWDL_DIAGNOSTIC(setAWDL_DFSP_CONFIG, apple80211_awdl_dfsp_config)
    MTK_AWDL_DIAGNOSTIC(setAWDL_DFSP_UCSA_CONFIG, apple80211_awdl_dfsp_ucsa_config)
    IOReturn setCOMPANION_SKYWALK_IF_CREATE(apple80211_companion_skywalk_if_create *) override;
    MTK_AWDL_DIAGNOSTIC(setAWDL_OOB_SEC_PAYLOAD_REQUEST, apple80211_awdl_af_sec_payload_request)
    IOReturn setLLW_PARAMS(apple80211_llw_params *) override;
    MTK_AWDL_DIAGNOSTIC(setTX_RATE, apple80211_tx_rate)
    IOReturn setP2P_COEX_PROTECTION(apple80211_p2p_coex_protection *) override;
    MTK_AWDL_DIAGNOSTIC(setPSF_DWELL, apple80211_awdl_psf_dwell_params)
    MTK_AWDL_DIAGNOSTIC(setAWDL_CONFIG, apple80211_awdl_config_request)
    MTK_AWDL_DIAGNOSTIC(setAWDL_RTG_PEER_STATS_CONFIG, apple80211_rtg_peer_stats_cfg)
#undef MTK_AWDL_DIAGNOSTIC

private:
    IOReturn record(const char *, IOReturn result = kIOReturnUnsupported);
    template <typename Action>
    IOReturn configure(const char *operation, Action action)
    {
        if (!configurationLock)
            return record(operation, kIOReturnNotReady);
        IOLockLock(configurationLock);
        const IOReturn result = record(operation, action());
        IOLockUnlock(configurationLock);
        return result;
    }

    IOReturn submitAction(IO80211Controller *, mbuf_t, uint32_t channel, int32_t rssi);
    IOReturn submitNativeAction(IO80211Controller *, const uint8_t *, size_t, uint32_t channel, int32_t rssi);
    void serviceNativeKeepalives(AirportItlwm *, uint64_t now, const MtkAwdl::UnicastAcks &);
    static void dispatchAwWindow(OSObject *, IOTimerEventSource *);
    void postAwEnd();
    IOTimerEventSource *awWindowTimer = nullptr;
    IOService *endProvider = nullptr;
    IOOptionBits endOptions = 0;
    bool windowStopping = false;
    uint32_t syncDisableGeneration = 0, observedDisableGeneration = 0;
    uint32_t awStartPosted = 0, awEndPosted = 0;
    uint64_t openAwEndUS = 0, lastAwStartUS = 0, lastAwPostUS = 0;
    uint64_t infraElapsedUS = 0, lastWindowSampleUS = 0;
    static void announcementTimerFired(OSObject *, IOTimerEventSource *);
    void sendAnnouncement(AirportItlwm *, uint64_t now, bool master);
    void refreshChannel(AirportItlwm *);
    uint8_t visitSlots[16] = {};
    bool visiting = false;
    uint8_t transitionChannel = 0, urgentChannel = 0;
    uint64_t urgentUntil = 0;
    uint32_t offchanMdnsToggle = 0;
    bool serviceVisitPlan(AirportItlwm *);
    void submitVisitPlan(AirportItlwm *, const uint8_t *, bool, uint64_t);
    uint64_t nextPeerVisitUS = 0;
    MtkAwdl::VisitTraffic heldVisit{};
    MtkAwdl::AnnouncementSchedule homeAnnouncements{};
    uint8_t infraChannel = 0;
    bool infraAllowed = false;
    uint8_t activeChannel = 0;
    MtkAwdl::SessionPolicy currentSessionPolicy{};
    MtkAwdl::SessionPlan currentSessionPlan{};
    MtkAwdl::AwayProbeTracker awayProbe{};
    MtkAwdl::AwayProbeStatus publishedAwayProbeStatus = MtkAwdl::AwayProbeStatus::Idle;
    uint8_t publishedAwayProbeCh = 0;
    uint32_t publishedAwayProbeEvents = 0;
    bool awayProbePublished = false;
    MtkAwdl::SessionMode publishedSessionMode = MtkAwdl::SessionMode::Discovery;
    uint8_t publishedSessionChannel = 0;
    uint8_t publishedSessionWidth = 0;
    uint8_t publishedSocial5G = 0;
    bool publishedAllowHomeData = true;
    uint8_t publishedSessionOwner[6] = {};
    bool publishedHasOwner = false;
    bool sessionStatePublished = false;
    MtkAwdl::BaTrace sessionTrace;
    uint32_t homeLockEpisodes = 0;
    uint32_t homeLockByAck = 0;
    uint32_t homeLockByRx = 0;
    uint32_t homeLockByTxq = 0;
    uint64_t lastHomeLockDiagUS = 0;
    MtkAwdl::MacRadioProfile buildRadioProfile() const;
    void updateSessionState(const MtkAwdl::MacRadioProfile &radio, const MtkAwdl::SessionPlan &plan,
                            uint64_t now);
    void publishAwayProbeState();
    void noteHomePreempt(uint8_t source, const uint8_t *mac, uint64_t ageUS,
                         uint8_t awayCh, uint64_t now);
    void observePeerTiming(const uint8_t *, size_t, uint32_t, int32_t rssi, uint64_t rxUS);
    void syncHardwareMac(AirportItlwm *);
    void syncIPv6State(AirportItlwm *);
    void syncNeighbors(uint64_t nowUS);
    void syncInterfaceDataStats(uint64_t nowUS);
    void serviceData(AirportItlwm *, uint64_t now);
    void drainDataCompletions();
    void resumeTxQueueIfNeeded();
    static void dataPumpFired(OSObject *, IOTimerEventSource *);
    static uint64_t clockUS();
    enum { dataDoneCapacity = 120, dataCapacity = 1024, rxBatchCapacity = 32 };
    friend class MtkLLWInterface;
    MtkLLWInterface *llw = nullptr; // shared workloop only
    MtkAwdl::LLWSetup llwSetup;
    bool llwParamsABI = false;
    bool peerControlEnabled = false;
    MtkAwdl::PeerCache peerCache;
    MtkAwdl::UnicastMI unicastMI;
    uint8_t llwBinding[6]{};
    void resetPeerControl();
    void servicePeerControl(AirportItlwm *, const MtkAwdl::AnnouncementCompletions &);
    uint32_t llwSetupPublished = 0;
    uint64_t llwSetupPollUS = 0;
    uint8_t llwBaPublished = 0;
    uint16_t llwSetupActive = 0;
    void publishLLWSetup(const MtkAwdl::AnnouncementCompletions &);
    bool llwMixed = false;
    MtkAwdl::LLWTxAudit llwAudit;
    MtkAwdl::LLWFlows llwFlows;
    uint16_t llwSequence = 0;
    unsigned llwQueued = 0;
    uint32_t llwRadio = 0, llwApple = 0, llwTid7 = 0, llwSkipped = 0;
    uint32_t llwSnapRx = 0, llwAppleRx = 0, llwUnmatched = 0, llwHT = 0;
    uint64_t llwPublishedUS = 0;
    uint32_t llwPublishedEvents = 0;
    thread_call_t llwCall = nullptr;
    IOLock *llwLock = nullptr;
    bool wantLLW = false;
    static void llwWorker(void *, void *);
    bool llwReady = false;
    struct DataFrame {
        uint64_t queuedUS;
        uint16_t length;
        uint8_t heldForChannel;
        bool lowLatency;
        uint8_t bytes[MtkAwdl::ethernetMax];
    };
    DataFrame *dataFrames = nullptr;
    IOSkywalkPacket *dataDone[dataDoneCapacity] = {};
    IOSkywalkPacket *rxBatch[rxBatchCapacity] = {};
    bool rxBatchUnicast[rxBatchCapacity] = {};
    unsigned rxBatchCount = 0;
    bool dataPumping = false;
    static constexpr uint64_t kDataResumeLateUS = 4000;
    ItlAWDL::PeerPauseState dataPause = {};
    ItlAWDL::PeerDataProbe dataProbe;
    MtkAwdl::RecentDataPeers dataActivity;
    MtkAwdlNeighborManager neighbors;
    uint64_t nextNdpSyncUS = 0;
    unsigned dataDoneCount = 0;
    unsigned dataCompletingCount = 0;
    unsigned dataHead = 0;
    unsigned dataQueued = 0;
    bool ipv6Enabled = false;
    MtkAwdl::DataLinkGrace dataLinkGrace;
    uint32_t dataLinkDowns = 0;
    IOTimerEventSource *dataPump = nullptr;
    bool dataPumpPending = false;
    bool txQueueBackpressured = false;
    uint32_t txQueueStalls = 0;
    uint32_t txQueueWakeups = 0;
    uint32_t publishedTxQueueStalls = 0;
    uint32_t publishedTxQueueWakeups = 0;
    uint32_t dataEct1Cleared = 0;
    uint64_t appliedHardwareMac = 0;
    bool hardwareMacActive = false;
    uint32_t dataOffered = 0;
    uint32_t dataRejected = 0;
    uint32_t dataTxQueued = 0;
    uint32_t dataAckQueued = 0;
    uint32_t offchanTxHeld = 0, offchanTxFlushed = 0;
    uint32_t dataRxSeen = 0;
    uint32_t dataRxUnicast = 0;
    uint32_t dataRxMulticast = 0;
    uint32_t dataRxParseFail = 0;
    uint32_t dataRxDelivered = 0;
    uint32_t dataRxDeliveredUnicast = 0;
    uint32_t publishedDataRxSeen = 0;
    uint32_t publishedDataRxDelivered = 0;
    uint32_t publishedDataOffered = 0;
    uint32_t publishedDataTxQueued = 0;
    uint64_t lastInterfaceStatsSyncUS = 0;
    uint64_t reportedTxUnicast = 0;
    uint64_t reportedTxMulticast = 0;
    uint64_t reportedRxUnicast = 0;
    uint64_t reportedRxMulticast = 0;
    uint8_t interfaceDataStatsBuf[0x680] = {};
    ItlAWDL::PeerSchedule peerSchedule = {};
    ItlAWDL::PeerSchedule visitSchedule = {};
    uint64_t visitLastSyncedAnnounceUS = 0;
    uint64_t visitLastRxReplyUS = 0;
    uint64_t visitRxReplyPendingUS = 0;
    bool visitAnnouncedSynced = false;
    uint32_t awayAlignedMif = 0;
    uint32_t awayRxReplyMif = 0;
    uint32_t awayDeferredMif = 0;
    struct PeerObservation {
        uint8_t address[6] = {};
        uint32_t channel = 0;
        uint32_t frames = 0;
        uint32_t schedules = 0;
        uint64_t lastFrameUS = 0;
        uint64_t lastScheduleUS = 0;
        uint64_t lastActionRxUS = 0;
        uint64_t lastDataRxUS = 0;
        uint32_t dataRxFrames = 0;
        uint64_t dataRateWindowUS = 0;
        uint32_t dataRateWindowFrames = 0;
        uint32_t dataRxLast1s = 0;
        uint64_t lastKeepaliveUS = 0;
        void noteDataRx(uint64_t rxUS) {
            ++dataRxFrames;
            if (rxUS > lastDataRxUS)
                lastDataRxUS = rxUS;
            if (!dataRateWindowUS || rxUS < dataRateWindowUS) {
                dataRateWindowUS = rxUS;
                dataRateWindowFrames = 1;
            } else if (rxUS - dataRateWindowUS < 1000000ULL) {
                ++dataRateWindowFrames;
            } else {
                dataRxLast1s = (rxUS - dataRateWindowUS < 2000000ULL) ? dataRateWindowFrames : 0;
                dataRateWindowUS = rxUS;
                dataRateWindowFrames = 1;
            }
        }
        uint32_t recentDataRx1s(uint64_t nowUS) const {
            if (!dataRateWindowUS || nowUS < dataRateWindowUS)
                return 0;
            const uint64_t elapsed = nowUS - dataRateWindowUS;
            if (elapsed < 1000000ULL)
                return dataRateWindowFrames > dataRxLast1s ? dataRateWindowFrames : dataRxLast1s;
            if (elapsed < 2000000ULL)
                return dataRateWindowFrames;
            return 0;
        }
        size_t lastActionLength = 0;
        int32_t lastActionRssi = 0;
        uint16_t keepaliveSeq = 0;
        uint8_t lastAction[MtkAwdl::nativeKeepaliveActionMax] = {};
        ItlAWDL::PeerSyncInfo sync = {};
        MtkAwdl::PeerElection election;
        MtkAwdl::ArpaName arpa = MtkAwdl::ArpaName::Absent;
    };
    static constexpr unsigned peerObservationLimit = MtkAwdl::awdlPeerObservationLimit;
    PeerObservation observedPeers[peerObservationLimit];
    uint64_t nextPeerReviewUS = 0;
    MtkAwdl::PeerIdentity testPeer;
    uint8_t timingPeer[6] = {};
    PeerObservation &recordPeer(const uint8_t *, size_t, uint32_t, int32_t, uint64_t, bool &);
    void reviewPeers(uint64_t);
    void publishTimingPeer();
    bool autoTimingAllowed() const;
    bool timingPeerLockedBySession(const uint8_t *candidate) const {
        return currentSessionPlan.hasOwner && candidate &&
            !currentSessionPlan.matchesOwner(candidate);
    }
    const uint8_t *queuedUnicastPeer() const;
    void bindTimingPeer(const uint8_t *mac, uint64_t now);
    uint64_t timingPeerBoundUS = 0;
    uint32_t targetFrames = 0;
    uint32_t targetSchedules = 0;
    enum class WindowState { NoSchedule, Stale, NoSlots, OffsetUnknown,
                             Collecting, LowAgreement, Waiting, Eligible };
    ItlAWDL::PeerWindowEvidence windowEvidence;
    uint32_t scheduleEpochs = 0;
    uint32_t sequencesPreserved = 0;
    uint32_t scheduleGaps = 0;
    uint32_t phaseReanchors = 0;
    uint32_t windowDeferred = 0;
    uint32_t lateWindowBuilds = 0;
    uint32_t untimedServiceQueued = 0;
    uint32_t sparseHomePauses = 0;
    WindowState lastWindowState = WindowState::NoSchedule;
    bool windowStatePublished = false;
    WindowState windowState(uint64_t) const;
    void publishWindowState(uint64_t);
    void noteSchedule(const ItlAWDL::PeerSyncInfo &, uint64_t, bool onHomeChannel = true);
    uint32_t verifiedAnnouncementsQueued = 0;
    uint32_t peerFirmwareBaseline = 0;
    MtkAwdl::AnnouncementSchedule announcements;
    uint32_t psfSent = 0, miSent = 0;
    void releaseNetwork();
    IOTimerEventSource *announcementTimer = nullptr;
    uint16_t announcementSequence = 0;
    uint32_t announcementAttempts = 0;
    uint32_t announcementsQueued = 0;
    uint32_t serviceAnnouncementsQueued = 0;
    uint32_t serviceRecordsQueued = 0;
    uint32_t masterIndicationRequests = 0;
    uint32_t masterIndicationAccepted = 0;
    uint64_t serviceRecordsReceived = 0;
    uint32_t masterIndicationLength = 0;
    bool masterIndicationHasAirDropPtr = false;
    bool masterIndicationHasAirDrop = false;
    uint8_t masterIndication[MtkAwdl::masterIndicationMax] = {};
    uint8_t masterIndicationSnapshot[MtkAwdl::masterIndicationMax] = {};
    MtkAwdl::AnnouncementCompletions lastCompletions;
    uint64_t announcementEpochUS = 0;
    MtkAwdl::AdvertisedElection lastAdvertisedElection;
    bool advertisedElectionPublished = false;
    uint8_t announcementTLVs[MtkAwdl::announcementTemplateMax + 44 + 3 +
        MtkAwdl::electionV2Length + 3 + MtkAwdl::syncTreeCapacity * 6] = {};
    uint8_t announcementFrame[2048] = {};
    uint32_t nativeKeepalives = 0;
    uint8_t rxActionLinear[MtkAwdl::maximumFrameLength] = {};
    unsigned rxActionCandidates = 0;
    unsigned rxActionSubmitted = 0;
    unsigned rxActionRejected = 0;
    unsigned rxActionBeforeNativeReady = 0;
    unsigned rxActionWhileSyncOff = 0;
    unsigned rxActionLinearized = 0;
    unsigned rxRejectMbuf = 0;
    unsigned rxRejectChan = 0;
    unsigned rxRejectRssi = 0;
    unsigned rxRejectHdr = 0;
    unsigned rxRejectBssid = 0;
    unsigned rxRejectSig = 0;
    unsigned rxRejectSub = 0;
    unsigned rxRejectTlv = 0;
    unsigned rxRejectNoSync = 0;
    unsigned rxRejectOther = 0;
    unsigned configurationChanges = 0;
    unsigned syncEnableCalls = 0;
    IOLock *configurationLock = nullptr;
    MtkAwdlConfiguration configuration;
    static UInt32 acceptTransmit(OSObject *, IOSkywalkTxSubmissionQueue *, IOSkywalkPacket *const *, UInt32, void *);
    static UInt32 deferReceive(OSObject *, IOSkywalkRxSubmissionQueue *, IOSkywalkPacket *const *, UInt32, void *);
    IOWorkLoop *workLoop = nullptr;
    IOSkywalkPacketBufferPool *txPool = nullptr;
    IOSkywalkPacketBufferPool *rxPool = nullptr;
    IOEventSource *queues[4] = {};
    uint64_t requestedMac = 0;
    unsigned queuesAdded = 0;
    bool nativeStarted = false;
    bool registrationAttempted = false;
};

bool mtkAwdlTahoeAbiMatches();
#endif
