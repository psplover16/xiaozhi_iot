#include "unity.h"
#include "cloud_proto_core.h"
#include <string.h>

/* G-06A: cloud protocol pure logic (mock-server scenarios mirrored
 * on host; on-device Unity run still pending hardware). */

static sensor_record_t make_rec(uint32_t epoch, uint16_t seq)
{
    sensor_record_t r = {0};
    r.timestamp = 1700000000U + seq;
    r.seq_id = seq;
    r.temperature = 265;
    r.humidity = 550;
    r.lux = 320;
    r.voc_index = 120;
    r.nox_index = 15;
    r.peak_voc = 180;
    r.status_flags = 0x1FU;
    sensor_record_set_epoch(&r, epoch);
    sensor_record_finalize_crc32(&r);
    return r;
}

TEST_CASE("G-06A device id + endpoint normalization", "[net_manager]")
{
    const uint8_t mac[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    char id[CLOUD_DEVICE_ID_LEN];
    TEST_ASSERT_TRUE(cloud_device_id_format(mac, id, sizeof(id)));
    TEST_ASSERT_EQUAL_STRING("xiaozhi-aabbccddeeff", id);
    char url[192];
    TEST_ASSERT_TRUE(cloud_endpoint_build("http://h:8080/api///",
                                          CLOUD_RECORDS_PATH,
                                          url, sizeof(url)));
    TEST_ASSERT_EQUAL_STRING("http://h:8080/api/v1/records/batch", url);
    TEST_ASSERT_TRUE(cloud_endpoint_build("https://example.com",
                                          CLOUD_VOICE_PATH,
                                          url, sizeof(url)));
    TEST_ASSERT_EQUAL_STRING("https://example.com/v1/voice/chat", url);
    TEST_ASSERT_FALSE(cloud_endpoint_build("", CLOUD_RECORDS_PATH,
                                           url, sizeof(url)));
    TEST_ASSERT_FALSE(cloud_endpoint_build("ws://example.com",
                                           CLOUD_RECORDS_PATH,
                                           url, sizeof(url)));
}

TEST_CASE("G-06A eligibility: off/empty/bad/no-token retain", "[net_manager]")
{
    TEST_ASSERT_EQUAL_INT(CLOUD_ELIGIBLE,
        cloud_check_eligible(true, "http://h", "tok"));
    TEST_ASSERT_EQUAL_INT(CLOUD_INELIGIBLE_DISABLED,
        cloud_check_eligible(false, "http://h", "tok"));
    TEST_ASSERT_EQUAL_INT(CLOUD_INELIGIBLE_NO_URL,
        cloud_check_eligible(true, "", "tok"));
    TEST_ASSERT_EQUAL_INT(CLOUD_INELIGIBLE_BAD_URL,
        cloud_check_eligible(true, "wss://h", "tok"));
    TEST_ASSERT_EQUAL_INT(CLOUD_INELIGIBLE_NO_TOKEN,
        cloud_check_eligible(true, "http://h", ""));
    TEST_ASSERT_EQUAL_UINT32(5000U, cloud_backoff_ms(0));
    TEST_ASSERT_EQUAL_UINT32(10000U, cloud_backoff_ms(1));
    TEST_ASSERT_EQUAL_UINT32(300000U, cloud_backoff_ms(99));
}

TEST_CASE("G-06A batch JSON v1 fields + deterministic retransmit",
          "[net_manager]")
{
    sensor_record_t recs[2] = {make_rec(3, 65534), make_rec(3, 65535)};
    recs[1].temperature = INVALID_TEMP_VALUE;
    recs[1].voc_index = INVALID_VOC_VALUE;
    sensor_record_finalize_crc32(&recs[1]);
    static char a[2048], b[2048]; /* 2-record batch fits; keep DRAM low */
    int na = cloud_batch_build_json(recs, 2, "xiaozhi-aabbccddeeff",
                                    a, sizeof(a));
    int nb = cloud_batch_build_json(recs, 2, "xiaozhi-aabbccddeeff",
                                    b, sizeof(b));
    TEST_ASSERT_TRUE(na > 0);
    TEST_ASSERT_EQUAL_INT(na, nb);
    TEST_ASSERT_EQUAL_STRING(a, b); /* lost-ACK retransmit identical */
    TEST_ASSERT_NOT_NULL(strstr(a, "\"schema_version\":1"));
    TEST_ASSERT_NOT_NULL(strstr(a,
        "\"batch_id\":\"xiaozhi-aabbccddeeff-3-65534-65535\""));
    TEST_ASSERT_NOT_NULL(strstr(a, "\"seq_epoch\":3"));
    TEST_ASSERT_NOT_NULL(strstr(a, "\"seq_from\":65534"));
    TEST_ASSERT_NOT_NULL(strstr(a, "\"seq_to\":65535"));
    TEST_ASSERT_NOT_NULL(strstr(a, "\"record_count\":2"));
    TEST_ASSERT_NOT_NULL(strstr(a, "\"temperature_c\":26.5"));
    TEST_ASSERT_NOT_NULL(strstr(a, "\"temperature_c\":null"));
    TEST_ASSERT_NOT_NULL(strstr(a, "\"voc_index\":null"));
    TEST_ASSERT_NOT_NULL(strstr(a, "\"peak_voc\":180"));
    TEST_ASSERT_NOT_NULL(strstr(a, "\"status_flags\":31"));
    char tiny[32];
    TEST_ASSERT_EQUAL_INT(-1, cloud_batch_build_json(
        recs, 2, "xiaozhi-aabbccddeeff", tiny, sizeof(tiny)));
}

TEST_CASE("G-06A segment: epoch wrap split + CRC stop", "[net_manager]")
{
    sensor_record_t recs[4] = {make_rec(0, 65534), make_rec(0, 65535),
                               make_rec(1, 0), make_rec(1, 1)};
    TEST_ASSERT_EQUAL_UINT(2U, (unsigned)cloud_segment_len(recs, 4));
    TEST_ASSERT_EQUAL_UINT(2U, (unsigned)cloud_segment_len(recs + 2, 2));
    recs[1].lux ^= 1U; /* corrupt CRC */
    TEST_ASSERT_EQUAL_UINT(1U, (unsigned)cloud_segment_len(recs, 4));
    recs[0].lux ^= 1U;
    TEST_ASSERT_EQUAL_UINT(0U, (unsigned)cloud_segment_len(recs, 4));
    /* seq gap / duplicate truncates instead of 422-poisoning */
    sensor_record_t gap[4] = {make_rec(0, 10), make_rec(0, 11),
                              make_rec(0, 13), make_rec(0, 14)};
    TEST_ASSERT_EQUAL_UINT(2U, (unsigned)cloud_segment_len(gap, 4));
    TEST_ASSERT_EQUAL_UINT(2U, (unsigned)cloud_segment_len(gap + 2, 2));
    sensor_record_t dup[3] = {make_rec(0, 10), make_rec(0, 10),
                              make_rec(0, 11)};
    TEST_ASSERT_EQUAL_UINT(1U, (unsigned)cloud_segment_len(dup, 3));
}

TEST_CASE("G-06A ACK full/partial/unconfirmed/auth", "[net_manager]")
{
    sensor_record_t recs[3] = {make_rec(0, 10), make_rec(0, 11),
                               make_rec(0, 12)};
    size_t acc = 99;
    TEST_ASSERT_EQUAL_INT(CLOUD_ACK_FULL, cloud_ack_evaluate(200,
        "{\"accepted_from\":10,\"accepted_to\":12,\"accepted_count\":3}",
        recs, 3, &acc));
    TEST_ASSERT_EQUAL_UINT(3U, (unsigned)acc);
    TEST_ASSERT_EQUAL_INT(CLOUD_ACK_PARTIAL, cloud_ack_evaluate(200,
        "{\"accepted_from\":10,\"accepted_to\":10,\"accepted_count\":1}",
        recs, 3, &acc));
    TEST_ASSERT_EQUAL_UINT(1U, (unsigned)acc);
    const char *bad[] = {
        "", /* 2xx, no ACK body */
        "{}",
        "{\"accepted_from\":10,\"accepted_to\":12}", /* missing count */
        "{\"accepted_from\":11,\"accepted_to\":12,\"accepted_count\":2}",
        "{\"accepted_from\":10,\"accepted_to\":12,\"accepted_count\":2}",
        "{\"accepted_from\":10,\"accepted_to\":13,\"accepted_count\":3}",
        "{\"accepted_from\":10,\"accepted_to\":12,\"accepted_count\":0}",
        "{\"accepted_from\":-10,\"accepted_to\":12,\"accepted_count\":3}",
        "{\"accepted_from\":10.0,\"accepted_to\":12,\"accepted_count\":3}",
        "{\"schema_version\":2,\"accepted_from\":10,"
        "\"accepted_to\":12,\"accepted_count\":3}",
        NULL,
    };
    for (int i = 0; bad[i] != NULL; i++) {
        acc = 99;
        TEST_ASSERT_EQUAL_INT(CLOUD_ACK_UNCONFIRMED,
            cloud_ack_evaluate(200, bad[i], recs, 3, &acc));
        TEST_ASSERT_EQUAL_UINT(0U, (unsigned)acc); /* retain all */
    }
    TEST_ASSERT_EQUAL_INT(CLOUD_ACK_AUTH,
        cloud_ack_evaluate(401, "{}", recs, 3, &acc));
    TEST_ASSERT_EQUAL_UINT(0U, (unsigned)acc);
    TEST_ASSERT_EQUAL_INT(CLOUD_ACK_TRANSPORT,
        cloud_ack_evaluate(0, NULL, recs, 3, &acc));
    TEST_ASSERT_EQUAL_INT(CLOUD_ACK_HTTP_ERROR,
        cloud_ack_evaluate(500, "{}", recs, 3, &acc));
}

TEST_CASE("G-06A health probe verdicts", "[net_manager]")
{
    TEST_ASSERT_EQUAL_INT(CLOUD_HEALTH_OK,
        cloud_health_evaluate(200, "{\"schema_version\":1,\"ok\":true}"));
    TEST_ASSERT_EQUAL_INT(CLOUD_HEALTH_AUTH,
        cloud_health_evaluate(401, "{}"));
    TEST_ASSERT_EQUAL_INT(CLOUD_HEALTH_NOT_DEPLOYED,
        cloud_health_evaluate(404, "{}"));
    TEST_ASSERT_EQUAL_INT(CLOUD_HEALTH_PROTOCOL,
        cloud_health_evaluate(200, "{}"));
    TEST_ASSERT_EQUAL_INT(CLOUD_HEALTH_PROTOCOL,
        cloud_health_evaluate(200, "{\"schema_version\":2}"));
    TEST_ASSERT_EQUAL_INT(CLOUD_HEALTH_TRANSPORT,
        cloud_health_evaluate(0, NULL));
}
