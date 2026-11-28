#pragma once
#ifdef HLAS_HAVE_NET

// path_utf8.h FÖRST: curl.h drar in winsock2.h och därmed windows.h, och
// path_utf8.h är stället som definierar NOMINMAX och WIN32_LEAN_AND_MEAN innan
// det händer.
#include "path_utf8.h"
#include <curl/curl.h>

#include "byte_source.h"
#include "HLas.h"
#include <cstdio>

namespace HLas::detail {

// Vad en misslyckad överföring BETYDER för anroparen, skilt från anropen som
// gjorde den.
//
// Samma uppdelning som CurlPlan: klassningen är ett beslut, och som en fri
// funktion över rena värden går den att pröva utan nät och utan server.

// Grov klass för ett fel som saknar HTTP-svar.
//
// Bruten förbindelse räknas som Connect och inte som Other: åtgärden är
// densamma som för en nekad uppkoppling — vänta och försök igen.
inline NetError net_error_for(CURLcode rc) {
    switch (rc) {
        case CURLE_COULDNT_RESOLVE_PROXY:
        case CURLE_COULDNT_RESOLVE_HOST:
        case CURLE_COULDNT_CONNECT:
        case CURLE_GOT_NOTHING:
        case CURLE_SEND_ERROR:
        case CURLE_RECV_ERROR:
        case CURLE_PARTIAL_FILE:
            return NetError::Connect;

        case CURLE_OPERATION_TIMEDOUT:
            return NetError::Timeout;

        // ⛔ CURLE_SSL_CACERT står inte med: den är ett alias för
        // CURLE_PEER_FAILED_VERIFICATION, och två lika case-värden kompilerar inte.
        case CURLE_SSL_CONNECT_ERROR:
        case CURLE_SSL_ENGINE_NOTFOUND:
        case CURLE_SSL_ENGINE_SETFAILED:
        case CURLE_SSL_CERTPROBLEM:
        case CURLE_SSL_CIPHER:
        case CURLE_PEER_FAILED_VERIFICATION:
        case CURLE_USE_SSL_FAILED:
        case CURLE_SSL_ENGINE_INITFAILED:
        case CURLE_SSL_CACERT_BADFILE:
        case CURLE_SSL_SHUTDOWN_FAILED:
        case CURLE_SSL_CRL_BADFILE:
        case CURLE_SSL_ISSUER_ERROR:
        case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
        case CURLE_SSL_INVALIDCERTSTATUS:
        case CURLE_SSL_CLIENTCERT:
            return NetError::Tls;

        default:
            return NetError::Other;
    }
}

// Felet efter en överföring som inte gav det begärda 206-svaret.
//
// `rc` är svaret från curl_easy_perform och `response_code` det
// CURLINFO_RESPONSE_CODE gav. Anropas bara när något gick fel: antingen är
// `rc` inte CURLE_OK, eller så är koden inte 206.
//
// Koden gäller bara när servern faktiskt svarade färdigt. Vid ett annat fel —
// en tidsgräns mitt i kroppen, en bruten förbindelse — kan koden redan vara
// 206, och den ska då INTE lämnas ut: anroparen hade läst "servern svarade"
// när det rätta beskedet är "försök igen".
inline SourceFailure transfer_failure(CURLcode rc, long response_code) {
    SourceFailure f;
    if (rc == CURLE_OK || rc == CURLE_HTTP_RETURNED_ERROR) {
        if (response_code > 0) {
            // Tre besked: servern vägrade (4xx, 5xx), servern skickade hela
            // filen i stället för intervallet (200), eller servern svarade
            // något annat än det begärda — en omdirigering utan mål, 204, 304.
            char buf[96];
            if (response_code >= 400)
                std::snprintf(buf, sizeof buf, "server returned HTTP %ld",
                              response_code);
            else if (response_code == 200)
                std::snprintf(buf, sizeof buf,
                              "server ignored Range (HTTP 200, expected 206)");
            else
                std::snprintf(buf, sizeof buf,
                              "unexpected HTTP status %ld (expected 206)",
                              response_code);
            f.http_status = response_code;
            f.message = buf;
            return f;
        }
        // Ingen kod alls. Med rc == CURLE_OK har HTTP-lagret ingen feltext att
        // ge — dess text för "inget fel" vore vilseledande i en fellogg.
        f.net_error = static_cast<uint8_t>(NetError::Other);
        f.message = (rc == CURLE_OK) ? "no HTTP response" : curl_easy_strerror(rc);
        return f;
    }
    f.net_error = static_cast<uint8_t>(net_error_for(rc));
    f.message = curl_easy_strerror(rc);
    return f;
}

} // namespace HLas::detail

#endif // HLAS_HAVE_NET
