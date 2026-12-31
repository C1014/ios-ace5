/* build.sh 45 (giuliac, 2026-12-28): the antennas the chip shares with the phone's 5G modem. Its firmware says which (WLFW message 0x0047:
 * nothing asked, TLV 0x10 back, a mask of 64 bits) and is told which it may use (0x0048: TLV 0x10, the mask granted). Android's driver asks
 * the modem in between, before the calibration; ath12k has neither message. There is no modem running beside this kernel on the board
 * that asks for it, so what the chip names it is given. The OnePlus Ace 5's WCN7850
 * (HMT.2.0) answers "not supported" (error 94): not asked by default. boot-arg nw_antenna: 0 not asked, 1 asked and granted, 2 asked only. */
int hakios_dada_wifi_antenna(void);
#define NW_QMI_ANTENNA_SWITCH_REQ	0x0047
#define NW_QMI_ANTENNA_GRANT_REQ	0x0048

struct nw_antenna_none {
	char nothing;
};

struct nw_antenna_grant {
	u8 grant_valid;
	u64 grant;
};

struct nw_antenna_switch_resp {
	struct qmi_response_type_v01 resp;
	u8 antenna_valid;
	u64 antenna;
};

static const struct qmi_elem_info nw_antenna_none_ei[] = {
	{ .data_type = QMI_EOTI, .array_type = NO_ARRAY, .tlv_type = QMI_COMMON_TLV_TYPE },
};

static const struct qmi_elem_info nw_antenna_grant_ei[] = {
	{ .data_type = QMI_OPT_FLAG, .elem_len = 1, .elem_size = sizeof(u8), .array_type = NO_ARRAY,
	  .tlv_type = 0x10, .offset = offsetof(struct nw_antenna_grant, grant_valid) },
	{ .data_type = QMI_UNSIGNED_8_BYTE, .elem_len = 1, .elem_size = sizeof(u64), .array_type = NO_ARRAY,
	  .tlv_type = 0x10, .offset = offsetof(struct nw_antenna_grant, grant) },
	{ .data_type = QMI_EOTI, .array_type = NO_ARRAY, .tlv_type = QMI_COMMON_TLV_TYPE },
};

static const struct qmi_elem_info nw_antenna_switch_resp_ei[] = {
	{ .data_type = QMI_STRUCT, .elem_len = 1, .elem_size = sizeof(struct qmi_response_type_v01), .array_type = NO_ARRAY,
	  .tlv_type = 0x02, .offset = offsetof(struct nw_antenna_switch_resp, resp), .ei_array = qmi_response_type_v01_ei },
	{ .data_type = QMI_OPT_FLAG, .elem_len = 1, .elem_size = sizeof(u8), .array_type = NO_ARRAY,
	  .tlv_type = 0x10, .offset = offsetof(struct nw_antenna_switch_resp, antenna_valid) },
	{ .data_type = QMI_UNSIGNED_8_BYTE, .elem_len = 1, .elem_size = sizeof(u64), .array_type = NO_ARRAY,
	  .tlv_type = 0x10, .offset = offsetof(struct nw_antenna_switch_resp, antenna) },
	{ .data_type = QMI_EOTI, .array_type = NO_ARRAY, .tlv_type = QMI_COMMON_TLV_TYPE },
};

static void nw_qmi_antenna_send(struct ath12k_base *ab, u32 mode)
{
	struct nw_antenna_none none = {};
	struct nw_antenna_switch_resp named = {};
	struct nw_antenna_grant grant = {};
	struct qmi_wlanfw_wlan_ini_resp_msg_v01 resp = {};
	struct qmi_txn txn;
	int ret, how = hakios_dada_wifi_antenna();

	if (how <= 0)
		return;
	ret = qmi_txn_init(&ab->qmi.handle, &txn, nw_antenna_switch_resp_ei, &named);
	if (ret < 0)
		return;
	ret = qmi_send_request(&ab->qmi.handle, NULL, &txn, NW_QMI_ANTENNA_SWITCH_REQ, 0, nw_antenna_none_ei, &none);
	if (ret < 0) {
		qmi_txn_cancel(&txn);
		ath12k_warn(ab, "qmi antenna: question not sent: %d\n", ret);
		return;
	}
	ret = qmi_txn_wait(&txn, msecs_to_jiffies(ATH12K_QMI_WLANFW_TIMEOUT_MS));
	ath12k_info(ab, "qmi antenna: before mode %u: wait %d, result %d err %d, shared with the modem (%u): 0x%llx\n", mode, ret,
		    named.resp.result, named.resp.error, named.antenna_valid, named.antenna);
	if (ret < 0 || named.resp.result || !named.antenna_valid || !named.antenna || how != 1)
		return;
	grant.grant_valid = 1;
	grant.grant = named.antenna;
	ret = qmi_txn_init(&ab->qmi.handle, &txn, qmi_wlanfw_wlan_ini_resp_msg_v01_ei, &resp);
	if (ret < 0)
		return;
	ret = qmi_send_request(&ab->qmi.handle, NULL, &txn, NW_QMI_ANTENNA_GRANT_REQ, 11, nw_antenna_grant_ei, &grant);
	if (ret < 0) {
		qmi_txn_cancel(&txn);
		ath12k_warn(ab, "qmi antenna: grant not sent: %d\n", ret);
		return;
	}
	ret = qmi_txn_wait(&txn, msecs_to_jiffies(ATH12K_QMI_WLANFW_TIMEOUT_MS));
	ath12k_info(ab, "qmi antenna: 0x%llx granted: wait %d, result %d err %d\n", grant.grant, ret, resp.resp.result, resp.resp.error);
}

