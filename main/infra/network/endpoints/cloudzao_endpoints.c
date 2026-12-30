#include "sdkconfig.h"
#include "cloudzao_endpoints.h"

// Production endpoints.
const char cloudzao_app_store_url[] = "";
const char cloudzao_app_store_bug_reports_url[] = "";
const char cloudzao_host[] = "https://ai.kiazoldyck.site:56667";
const char cloudzao_ota_url[] = "https://ai.kiazoldyck.site:56667/config";
const char cloudzao_profile_url[] = "";
const char cloudzao_profile_confirm_url[] = "";
const char cloudzao_profile_rebuild_url[] = "";
const char cloudzao_app_download_url[] = "";
const char cloudzao_news_base_url[] = "https://news.kiazoldyck.site:56667/api/news";
const char cloudzao_news_today_url[] = "https://news.kiazoldyck.site:56667/api/news/today";
const char cloudzao_news_refresh_url[] = "https://news.kiazoldyck.site:56667/api/news/refresh";
// 与 nas/news/.env 的 ADMIN_TOKEN 保持一致；用于设备端「重新抓取」POST /api/news/refresh。
const char cloudzao_news_admin_token[] = "6608646b635d051a35d574423bc52da4";
const char cloudzao_resource_host[] = "";
const char yunxin_binding_url[] = "";
#if CONFIG_PRODUCT_GLOBAL
const char yunxin_ota_url[] = "";
const char yunxin_app_key[] = "";
const char cloudzao_push_resources_host[] = "";
#else
const char yunxin_ota_url[] = "";
const char yunxin_app_key[] = "";
const char cloudzao_push_resources_host[] = "";
#endif
const char yunxin_websocket_url[] = "";
const char yunxin_token[] = "";
const char cloudzao_dictionaries_url[] = "";
const char cloudzao_book_tools_url[] = "";
const char cloudzao_font_pack_download_url[] = "";
const char cloudzao_path_asr_transcribe[] = "";
const char cloudzao_path_checklist_items_all[] = "/api/checklist/items";
const char cloudzao_path_checklist_item_prefix[] = "/api/checklist/items/";
const char cloudzao_path_checklist_item_complete_suffix[] = "/complete";
const char cloudzao_path_checklist_item_reopen_suffix[] = "/reopen";
const char cloudzao_path_checklist_voice[] = "/api/checklist/voice";
const char cloudzao_path_files_upload_init[] = "/api/files/upload/init";
const char cloudzao_path_files_upload_prefix[] = "/api/files/upload/";
const char cloudzao_path_files_upload_complete_suffix[] = "/complete";
const char cloudzao_path_tasks_prefix[] = "/api/tasks/";
const char cloudzao_path_documents_prefix[] = "/api/documents/";
const char cloudzao_path_weather_latest[] = "";
const char cloudzao_path_device_settings_tts[] = "";
const char cloudzao_audiobook_preview_url[] = "";
const char cloudzao_audiobook_voices_url[] = "";
const char cloudzao_audiobook_ws_url[] = "";
const char cloudzao_path_push_resources_next[] = "";
const char cloudzao_path_push_resources[] = "";
const char cloudzao_reading_sync_url[] = "";
const char cloudzao_plan_balance_url[] = "";
const char cloudzao_vision_upload_host[] = "";
const char cloudzao_path_vision_upload[] = "";

const char cloudzao_log_upload_host[] = "";
const char cloudzao_path_device_logs[] = "";

const char cloudzao_workbuddy_host[] = "";
const char cloudzao_path_workbuddy_authorization[] = "";
const char cloudzao_path_workbuddy_authorization_sessions[] = "";
const char cloudzao_path_workbuddy_text_turn[] = "";
const char cloudzao_path_workbuddy_asr_stream[] = "";
const char cloudzao_path_workbuddy_local_messages[] = "";
const char cloudzao_path_workbuddy_local_status[] = "";
const char cloudzao_path_workbuddy_local_reply[] = "";
