/*
 * Get Software's windows on Linux (gtkweb.h): WebKitGTK 6.0's view in a GTK
 * 4 window, with back, forward, reload, the address and the sites' menu
 * in its header bar, the downloads' rows and a status line under the
 * page, and the downloads' history beside it.  What is a download, where it
 * is written and what its rows say are the Swift side's (WebGTK.swift,
 * WebGet.swift).
 */
#ifdef __linux__

#include "gtkweb.h"
#include "gtkbrowser.h"

#include <dirent.h>
#include <gtk/gtk.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <webkit/webkit.h>

typedef struct {
    int id;
    GtkWidget *win, *view, *address, *lock, *host, *back, *forward, *reload, *rows, *status;
    GtkWidget *prompt; /* Ctrl+L's Go to Address, while it is open */
    GtkWidget *downloads, *history, *history_list; /* the history's button, panel and list */
    /* A server's sign-in: the request asked about, its prompt, and those waiting. */
    WebKitAuthenticationRequest *auth_request;
    GtkWidget *auth, *auth_user, *auth_password, *auth_remember;
    char *auth_text, *auth_host, *auth_realm;
    GQueue *auth_waiting;
    bool editing; /* the page's focus is in a text field (its script says) */
} webwin;

typedef struct {
    int id;
    int win;
    WebKitDownload *download; /* NULL: our own request for a broken one's rest */
    bool failed;
    char *path;    /* the file it is written to */
    char *partial; /* a second name for its bytes so far (path.part), kept when it breaks */
    bool linked;
    /* Our own request: its address, the server's validator, the bytes
     * there before it, its total, and what came. */
    char *uri, *validator;
    SoupMessage *msg;
    GCancellable *cancel;
    GInputStream *in;
    GOutputStream *out;
    goffset offset, total, got;
} webdl;

static struct {
    bool ready, done;
    bbweb_handler handler;
    WebKitNetworkSession *session;
    GHashTable *windows;   /* id -> webwin */
    GHashTable *downloads; /* id -> webdl */
    int next_win, next_dl;
    char *bookmarks;
    char *data_dir;
    SoupSession *fetcher;  /* intermediates' fetches */
    SoupSession *resumer;  /* broken downloads' rests */
    GHashTable *credentials; /* "host:port\nrealm" -> "user\npassword" signed in with this run (memory only) */
    GHashTable *issuers;   /* CA Issuers URL -> GBytes (DER) of a verified chain's */
    GHashTable *allowed;   /* "host\nleaf's SHA-256" allowed by a chain we verified */
} web;

static bool emit(int event, int win, int dl, const char *a, const char *b, const char *c, int64_t value)
{
    return web.handler ? web.handler(event, win, dl, a, b, c, value) : false;
}

static webwin *win_of(int id) { return g_hash_table_lookup(web.windows, GINT_TO_POINTER(id)); }

static webwin *win_of_view(WebKitWebView *view)
{
    GHashTableIter it;
    gpointer key, value;
    g_hash_table_iter_init(&it, web.windows);
    while (g_hash_table_iter_next(&it, &key, &value))
        if (((webwin *)value)->view == GTK_WIDGET(view))
            return value;
    return NULL;
}

/* ---- The page ---- */

static void update_buttons(webwin *w)
{
    WebKitWebView *v = WEBKIT_WEB_VIEW(w->view);
    gtk_widget_set_sensitive(w->back, webkit_web_view_can_go_back(v));
    gtk_widget_set_sensitive(w->forward, webkit_web_view_can_go_forward(v));
    bool loading = webkit_web_view_is_loading(v);
    gtk_button_set_icon_name(GTK_BUTTON(w->reload), loading ? "process-stop-symbolic" : "view-refresh-symbolic");
    gtk_widget_set_tooltip_text(w->reload, loading ? "Stop" : "Reload");
}

/* The address shown: the page's host alone (a file's name), with a lock
 * for https and an open one for http, the whole address on hover. */
static void show_address(webwin *w, const char *uri)
{
    bool blank = !uri || !*uri || g_str_has_prefix(uri, "about:");
    GUri *u = blank ? NULL : g_uri_parse(uri, G_URI_FLAGS_NONE, NULL);
    const char *scheme = u ? g_uri_get_scheme(u) : NULL;
    char *shown = NULL;
    if (u && g_uri_get_host(u) && *g_uri_get_host(u))
        shown = g_strdup(g_uri_get_host(u));
    else if (u && g_uri_get_path(u))
        shown = g_path_get_basename(g_uri_get_path(u));
    gtk_label_set_text(GTK_LABEL(w->host), shown ? shown : (blank ? "" : uri));
    bool https = scheme && g_ascii_strcasecmp(scheme, "https") == 0;
    bool http = scheme && g_ascii_strcasecmp(scheme, "http") == 0;
    gtk_image_set_from_icon_name(GTK_IMAGE(w->lock), https ? "channel-secure-symbolic" : "channel-insecure-symbolic");
    gtk_widget_set_visible(w->lock, https || http);
    char *tip = blank ? NULL : g_strdup_printf("%s%s", http ? "Not secure: " : "", uri);
    gtk_widget_set_tooltip_text(w->address, tip);
    g_free(tip);
    g_free(shown);
    if (u)
        g_uri_unref(u);
}

static void on_notify(GObject *o, GParamSpec *spec, gpointer data)
{
    webwin *w = data;
    WebKitWebView *v = WEBKIT_WEB_VIEW(w->view);
    const char *name = g_param_spec_get_name(spec);
    if (strcmp(name, "uri") == 0) {
        show_address(w, webkit_web_view_get_uri(v));
    } else if (strcmp(name, "title") == 0) {
        const char *title = webkit_web_view_get_title(v);
        gtk_window_set_title(GTK_WINDOW(w->win), title && *title ? title : "Get Software");
    }
    update_buttons(w);
}

static gboolean on_decide(WebKitWebView *view, WebKitPolicyDecision *decision, WebKitPolicyDecisionType type,
                          gpointer data)
{
    webwin *w = data;
    if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
        WebKitResponsePolicyDecision *r = WEBKIT_RESPONSE_POLICY_DECISION(decision);
        WebKitURIResponse *response = webkit_response_policy_decision_get_response(r);
        SoupMessageHeaders *headers = webkit_uri_response_get_http_headers(response);
        const char *disposition = headers ? soup_message_headers_get_one(headers, "Content-Disposition") : NULL;
        bool can_show = webkit_response_policy_decision_is_mime_type_supported(r);
        if (emit(BBWEB_RESPONSE, w->id, 0, webkit_uri_response_get_uri(response),
                 webkit_uri_response_get_mime_type(response), disposition, can_show))
            webkit_policy_decision_download(decision);
        else
            webkit_policy_decision_use(decision);
        return true;
    }
    WebKitNavigationAction *action =
        webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
    if (webkit_navigation_action_is_user_gesture(action))
        emit(BBWEB_GESTURE, w->id, 0, NULL, NULL, NULL, 0);
    const char *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
    if (uri && (g_str_has_prefix(uri, "mailto:") || g_str_has_prefix(uri, "tel:"))) {
        webkit_policy_decision_ignore(decision);
        return true;
    }
    if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
        /* A link to a new window opens here. */
        if (uri)
            webkit_web_view_load_uri(view, uri);
        webkit_policy_decision_ignore(decision);
        return true;
    }
    return false;
}

static gboolean on_load_failed(WebKitWebView *view, WebKitLoadEvent event, char *uri, GError *error, gpointer data)
{
    webwin *w = data;
    /* A load that became a download, or was stopped, is no failure. */
    if (g_error_matches(error, WEBKIT_POLICY_ERROR, WEBKIT_POLICY_ERROR_FRAME_LOAD_INTERRUPTED_BY_POLICY_CHANGE) ||
        g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED))
        return true;
    char *text = g_strdup_printf("Not loaded: %s (%s)", error->message, uri);
    gtk_label_set_text(GTK_LABEL(w->status), text);
    g_free(text);
    return true;
}

/* ---- A server's missing intermediate ----
 *
 * Some servers send their own certificate without the intermediate that
 * signed it (macintoshgarden.org's sends only its leaf, from Sectigo's
 * "Public Server Authentication CA DV R36").  macOS's and Windows's
 * verifiers, and desktop browsers, fetch the missing one from the address
 * the leaf names for it (its Authority Information Access extension's "CA
 * Issuers"); GnuTLS, and so WebKitGTK, don't, and the page fails as from an
 * unknown authority.  So, as the browsers do: on that failure the leaf's CA
 * Issuers address is read, the intermediate fetched (small, http or https,
 * a short time, at most two levels up), and the whole chain verified here
 * against the system's trust store (SSL_CERT_FILE's instead when it is set,
 * as OpenSSL and curl do; the tests' own root) for the page's host as a
 * server.  Only a chain with no error at all lets that very leaf be
 * accepted for that host (webkit_network_session_allow_tls_certificate_for_host)
 * and the page load again; anything else leaves the failure as it was.
 * Intermediates of chains that verified are kept, in memory and in the Web
 * folder's Intermediates, so later loads need no fetch (a kept one is
 * verified again each time, so it can never make anything trusted). */

enum { AIA_MAX_SIZE = 64 * 1024, AIA_MAX_DEPTH = 2, AIA_TIMEOUT = 10 };

/* One DER element at *p: its tag, contents and their length; *p moved past it. */
static bool der_next(const guint8 **p, const guint8 *end, guint8 *tag, const guint8 **body, gsize *len)
{
    const guint8 *q = *p;
    if (end - q < 2)
        return false;
    *tag = *q++;
    gsize n = *q++;
    if (n & 0x80) {
        int bytes = n & 0x7f;
        if (bytes < 1 || bytes > 4 || end - q < bytes)
            return false;
        n = 0;
        while (bytes--)
            n = (n << 8) | *q++;
    }
    if ((gsize)(end - q) < n)
        return false;
    *body = q;
    *len = n;
    *p = q + n;
    return true;
}

/* The first http or https CA Issuers address in a certificate's Authority
 * Information Access extension (g_free it), NULL if none. */
static char *aia_issuers_url(const guint8 *der, gsize size)
{
    static const guint8 aia_oid[] = {0x2b, 0x06, 0x01, 0x05, 0x05, 0x07, 0x01, 0x01};    /* 1.3.6.1.5.5.7.1.1 */
    static const guint8 issuers_oid[] = {0x2b, 0x06, 0x01, 0x05, 0x05, 0x07, 0x30, 0x02}; /* 1.3.6.1.5.5.7.48.2 */
    const guint8 *p = der, *end = der + size, *body;
    gsize len;
    guint8 tag;
    /* Certificate ::= SEQUENCE { tbsCertificate SEQUENCE { ... [3] extensions } ... } */
    if (!der_next(&p, end, &tag, &body, &len) || tag != 0x30)
        return NULL;
    p = body, end = body + len;
    if (!der_next(&p, end, &tag, &body, &len) || tag != 0x30)
        return NULL;
    const guint8 *t = body, *tend = body + len;
    while (t < tend) {
        if (!der_next(&t, tend, &tag, &body, &len))
            return NULL;
        if (tag != 0xa3)
            continue;
        const guint8 *e = body, *eend = body + len;
        if (!der_next(&e, eend, &tag, &body, &len) || tag != 0x30)
            return NULL;
        e = body, eend = body + len;
        while (e < eend) {
            const guint8 *x, *xend, *oid, *value = NULL;
            gsize oid_len, value_len = 0;
            if (!der_next(&e, eend, &tag, &body, &len) || tag != 0x30)
                return NULL;
            x = body, xend = body + len;
            if (!der_next(&x, xend, &tag, &oid, &oid_len) || tag != 0x06)
                return NULL;
            while (x < xend) { /* critical BOOLEAN, then the OCTET STRING */
                if (!der_next(&x, xend, &tag, &body, &len))
                    return NULL;
                if (tag == 0x04)
                    value = body, value_len = len;
            }
            if (oid_len != sizeof aia_oid || memcmp(oid, aia_oid, sizeof aia_oid) != 0 || !value)
                continue;
            /* AuthorityInfoAccessSyntax ::= SEQUENCE OF AccessDescription
             * { accessMethod OID, accessLocation GeneralName } */
            const guint8 *a = value, *aend = value + value_len;
            if (!der_next(&a, aend, &tag, &body, &len) || tag != 0x30)
                return NULL;
            a = body, aend = body + len;
            while (a < aend) {
                const guint8 *d, *dend, *name;
                gsize name_len;
                if (!der_next(&a, aend, &tag, &body, &len) || tag != 0x30)
                    return NULL;
                d = body, dend = body + len;
                if (!der_next(&d, dend, &tag, &oid, &oid_len) || tag != 0x06)
                    return NULL;
                if (!der_next(&d, dend, &tag, &name, &name_len))
                    return NULL;
                /* uniformResourceIdentifier [6] IA5String */
                if (tag != 0x86 || oid_len != sizeof issuers_oid || memcmp(oid, issuers_oid, sizeof issuers_oid) != 0 ||
                    name_len == 0 || name_len > 2048)
                    continue;
                bool printable = true;
                for (gsize i = 0; i < name_len; i++)
                    printable = printable && name[i] > 0x20 && name[i] < 0x7f;
                char *url = printable ? g_strndup((const char *)name, name_len) : NULL;
                if (url && (g_str_has_prefix(url, "http://") || g_str_has_prefix(url, "https://")))
                    return url;
                g_free(url);
            }
            return NULL;
        }
        return NULL;
    }
    return NULL;
}

static GBytes *cert_der(GTlsCertificate *c)
{
    GByteArray *der = NULL;
    g_object_get(c, "certificate", &der, NULL);
    return der ? g_byte_array_free_to_bytes(der) : NULL;
}

/* A certificate from its DER, with its issuer (NULL: none). */
static GTlsCertificate *cert_new(GBytes *der, GTlsCertificate *issuer)
{
    GByteArray *a = g_byte_array_new();
    g_byte_array_append(a, g_bytes_get_data(der, NULL), (guint)g_bytes_get_size(der));
    GTlsCertificate *c = g_initable_new(g_tls_backend_get_certificate_type(g_tls_backend_get_default()), NULL, NULL,
                                        "certificate", a, "issuer", issuer, NULL);
    g_byte_array_unref(a);
    return c;
}

/* What an issuer's address served, as DER: DER itself or PEM's first
 * certificate (PKCS #7 bundles are not taken); NULL if neither. */
static GBytes *issuer_der(GBytes *data)
{
    gsize size;
    const char *bytes = g_bytes_get_data(data, &size);
    if (size > 2 && (guint8)bytes[0] == 0x30)
        return g_bytes_ref(data);
    if (size > 10 && g_strstr_len(bytes, (gssize)MIN(size, 256), "-----BEGIN CERTIFICATE-----")) {
        GTlsCertificate *c = g_tls_certificate_new_from_pem(bytes, (gssize)size, NULL);
        GBytes *der = c ? cert_der(c) : NULL;
        if (c)
            g_object_unref(c);
        return der;
    }
    return NULL;
}

static char *issuer_cache_path(const char *url)
{
    char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA256, url, -1);
    char *name = g_strconcat(sum, ".der", NULL);
    char *path = g_build_filename(web.data_dir, "Intermediates", name, NULL);
    g_free(name);
    g_free(sum);
    return path;
}

static char *allowed_key(const char *host, GBytes *leaf)
{
    char *sum = g_compute_checksum_for_bytes(G_CHECKSUM_SHA256, leaf);
    char *key = g_strconcat(host, "\n", sum, NULL);
    g_free(sum);
    return key;
}

/* The trust store the chain is verified against. */
static GTlsDatabase *trust_store(void)
{
    static GTlsDatabase *db;
    if (!db) {
        const char *file = g_getenv("SSL_CERT_FILE");
        if (file && *file)
            db = g_tls_file_database_new(file, NULL);
        if (!db)
            db = g_tls_backend_get_default_database(g_tls_backend_get_default());
    }
    return db;
}

typedef struct {
    int win;
    char *uri, *host, *url; /* the page, its host, the address being fetched */
    guint16 port;
    GBytes *leaf;
    GPtrArray *chain; /* GBytes: the intermediates, the leaf's issuer first */
    GPtrArray *urls;  /* where each came from */
    GTlsCertificateFlags errors;
    GCancellable *cancel;
    guint timeout;
    GByteArray *got;
    GInputStream *stream;
} aia_job;

static void aia_free(aia_job *j)
{
    if (j->timeout)
        g_source_remove(j->timeout);
    g_clear_object(&j->stream);
    g_clear_object(&j->cancel);
    if (j->got)
        g_byte_array_unref(j->got);
    g_ptr_array_unref(j->chain);
    g_ptr_array_unref(j->urls);
    g_bytes_unref(j->leaf);
    g_free(j->uri);
    g_free(j->host);
    g_free(j->url);
    g_free(j);
}

/* The status line's words for a certificate that can't be trusted. */
static void tls_say(int win, const char *host, GTlsCertificateFlags errors)
{
    webwin *w = win_of(win);
    if (!w)
        return;
    char *text = g_strdup_printf("Not loaded: %s's secure connection could not be trusted (its certificate %s)", host,
                                 errors & G_TLS_CERTIFICATE_EXPIRED       ? "has expired"
                                 : errors & G_TLS_CERTIFICATE_BAD_IDENTITY ? "is for another site"
                                 : errors & G_TLS_CERTIFICATE_UNKNOWN_CA   ? "is not from a known authority"
                                                                           : "is not valid");
    gtk_label_set_text(GTK_LABEL(w->status), text);
    g_free(text);
}

static void aia_fetch(aia_job *j);

/* The next intermediate up (its reference taken), from j->url. */
static void aia_add(aia_job *j, GBytes *der)
{
    g_ptr_array_add(j->chain, der);
    g_ptr_array_add(j->urls, g_strdup(j->url));
}

/* A chain that verified: its intermediates kept by their addresses. */
static void aia_keep(const char *url, GBytes *der)
{
    if (g_hash_table_contains(web.issuers, url))
        return;
    g_hash_table_insert(web.issuers, g_strdup(url), g_bytes_ref(der));
    char *path = issuer_cache_path(url), *folder = g_path_get_dirname(path);
    g_mkdir_with_parents(folder, 0700);
    g_file_set_contents(path, g_bytes_get_data(der, NULL), (gssize)g_bytes_get_size(der), NULL);
    g_free(folder);
    g_free(path);
}


/* The chain as far as it goes, verified: done (allowed and loaded again,
 * or refused), or one more level fetched. */
static void aia_check(aia_job *j)
{
    GTlsCertificate *issuer = NULL;
    for (guint i = j->chain->len; i-- > 0;) {
        GTlsCertificate *c = cert_new(g_ptr_array_index(j->chain, i), issuer);
        if (issuer)
            g_object_unref(issuer);
        issuer = c;
        if (!c)
            break;
    }
    GTlsCertificate *leaf = issuer ? cert_new(j->leaf, issuer) : NULL;
    GSocketConnectable *identity = g_network_address_new(j->host, j->port);
    GTlsCertificateFlags flags =
        leaf ? g_tls_database_verify_chain(trust_store(), leaf, G_TLS_DATABASE_PURPOSE_AUTHENTICATE_SERVER, identity,
                                           NULL, G_TLS_DATABASE_VERIFY_NONE, NULL, NULL)
             : G_TLS_CERTIFICATE_GENERIC_ERROR;
    g_object_unref(identity);
    if (issuer)
        g_object_unref(issuer);
    /* The leaf as the server sent it, accepted for this host alone. */
    GTlsCertificate *sent = flags == 0 ? cert_new(j->leaf, NULL) : NULL;
    if (sent) {
        webkit_network_session_allow_tls_certificate_for_host(web.session, sent, j->host);
        g_object_unref(sent);
        g_hash_table_add(web.allowed, allowed_key(j->host, j->leaf));
        for (guint i = 0; i < j->chain->len; i++)
            aia_keep(g_ptr_array_index(j->urls, i), g_ptr_array_index(j->chain, i));
        g_printerr("web: %s's certificate chain completed from its CA Issuers address and verified\n", j->host);
        webwin *w = win_of(j->win);
        if (w)
            webkit_web_view_load_uri(WEBKIT_WEB_VIEW(w->view), j->uri);
        if (leaf)
            g_object_unref(leaf);
        aia_free(j);
        return;
    }
    /* An intermediate signed by another one: its issuer fetched too. */
    char *next = NULL;
    if (flags == G_TLS_CERTIFICATE_UNKNOWN_CA && j->chain->len < AIA_MAX_DEPTH) {
        gsize size;
        GBytes *top = g_ptr_array_index(j->chain, j->chain->len - 1);
        const guint8 *der = g_bytes_get_data(top, &size);
        next = aia_issuers_url(der, size);
    }
    if (leaf)
        g_object_unref(leaf);
    if (next) {
        g_free(j->url);
        j->url = next;
        return aia_fetch(j);
    }
    g_printerr("web: %s's certificate chain from its CA Issuers address does not verify (flags 0x%x)\n", j->host,
               (unsigned)flags);
    tls_say(j->win, j->host, flags);
    aia_free(j);
}

/* What was fetched: kept for this run (and later ones) once its chain
 * verifies; here, taken into the chain. */
static void aia_got(aia_job *j, GBytes *data)
{
    GBytes *der = data ? issuer_der(data) : NULL;
    if (!der) {
        g_printerr("web: %s's CA Issuers address %s gave no certificate\n", j->host, j->url);
        tls_say(j->win, j->host, j->errors);
        aia_free(j);
        return;
    }
    aia_add(j, der);
    aia_check(j);
}

static void aia_read(GObject *o, GAsyncResult *r, gpointer data);

static gboolean aia_timed_out(gpointer data)
{
    aia_job *j = data;
    j->timeout = 0;
    g_cancellable_cancel(j->cancel);
    return G_SOURCE_REMOVE;
}

static void aia_fail(aia_job *j, const char *why)
{
    g_printerr("web: %s's CA Issuers address %s: %s\n", j->host, j->url, why);
    tls_say(j->win, j->host, j->errors);
    aia_free(j);
}

static void aia_read(GObject *o, GAsyncResult *r, gpointer data)
{
    aia_job *j = data;
    GError *error = NULL;
    GBytes *part = g_input_stream_read_bytes_finish(G_INPUT_STREAM(o), r, &error);
    if (!part) {
        aia_fail(j, error ? error->message : "read failed");
        g_clear_error(&error);
        return;
    }
    gsize n = g_bytes_get_size(part);
    if (n == 0) {
        g_bytes_unref(part);
        GBytes *all = g_byte_array_free_to_bytes(j->got);
        j->got = NULL;
        aia_got(j, all);
        g_bytes_unref(all);
        return;
    }
    if (j->got->len + n > AIA_MAX_SIZE) {
        g_bytes_unref(part);
        return aia_fail(j, "too large for a certificate");
    }
    g_byte_array_append(j->got, g_bytes_get_data(part, NULL), (guint)n);
    g_bytes_unref(part);
    g_input_stream_read_bytes_async(j->stream, 16384, G_PRIORITY_DEFAULT, j->cancel, aia_read, j);
}

static void aia_sent(GObject *o, GAsyncResult *r, gpointer data)
{
    aia_job *j = data;
    GError *error = NULL;
    SoupMessage *m = g_object_get_data(G_OBJECT(j->cancel), "bb-msg");
    j->stream = soup_session_send_finish(SOUP_SESSION(o), r, &error);
    if (!j->stream) {
        aia_fail(j, error ? error->message : "not fetched");
        g_clear_error(&error);
        return;
    }
    if (soup_message_get_status(m) != SOUP_STATUS_OK)
        return aia_fail(j, soup_message_get_reason_phrase(m) ? soup_message_get_reason_phrase(m) : "not found");
    goffset length = soup_message_headers_get_content_length(soup_message_get_response_headers(m));
    if (length > AIA_MAX_SIZE)
        return aia_fail(j, "too large for a certificate");
    j->got = g_byte_array_new();
    g_input_stream_read_bytes_async(j->stream, 16384, G_PRIORITY_DEFAULT, j->cancel, aia_read, j);
}

/* j->url's certificate: from memory, the Web folder or the network. */
static void aia_fetch(aia_job *j)
{
    GBytes *kept = g_hash_table_lookup(web.issuers, j->url);
    if (kept) {
        aia_add(j, g_bytes_ref(kept));
        return aia_check(j);
    }
    char *path = issuer_cache_path(j->url), *contents = NULL;
    gsize size = 0;
    if (g_file_get_contents(path, &contents, &size, NULL) && size > 0 && size <= AIA_MAX_SIZE) {
        g_free(path);
        GBytes *der = g_bytes_new_take(contents, size);
        aia_add(j, der);
        return aia_check(j);
    }
    g_free(contents);
    g_free(path);
    SoupMessage *m = soup_message_new("GET", j->url);
    if (!m)
        return aia_fail(j, "not an address");
    if (!web.fetcher)
        web.fetcher = soup_session_new_with_options("timeout", AIA_TIMEOUT, "idle-timeout", AIA_TIMEOUT, "user-agent",
                                                    "Blue Box", NULL);
    g_printerr("web: fetching %s's intermediate certificate from %s\n", j->host, j->url);
    g_clear_object(&j->cancel);
    g_clear_object(&j->stream);
    j->cancel = g_cancellable_new();
    g_object_set_data_full(G_OBJECT(j->cancel), "bb-msg", m, g_object_unref);
    if (j->timeout)
        g_source_remove(j->timeout);
    j->timeout = g_timeout_add_seconds(AIA_TIMEOUT + 5, aia_timed_out, j);
    soup_session_send_async(web.fetcher, m, G_PRIORITY_DEFAULT, j->cancel, aia_sent, j);
}

static gboolean on_tls_failed(WebKitWebView *view, char *uri, GTlsCertificate *certificate,
                              GTlsCertificateFlags errors, gpointer data)
{
    webwin *w = data;
    GUri *u = g_uri_parse(uri, G_URI_FLAGS_NONE, NULL);
    const char *host = u && g_uri_get_host(u) ? g_uri_get_host(u) : NULL;
    GBytes *leaf = (errors & G_TLS_CERTIFICATE_UNKNOWN_CA) && host ? cert_der(certificate) : NULL;
    char *url = NULL, *key = leaf ? allowed_key(host, leaf) : NULL;
    if (leaf && !g_hash_table_contains(web.allowed, key)) {
        gsize size;
        const guint8 *der = g_bytes_get_data(leaf, &size);
        url = aia_issuers_url(der, size);
    }
    g_free(key);
    if (!url) {
        tls_say(w->id, host ? host : uri, errors);
    } else {
        aia_job *j = g_new0(aia_job, 1);
        j->win = w->id;
        j->uri = g_strdup(uri);
        j->host = g_strdup(host);
        j->url = url;
        int port = g_uri_get_port(u);
        j->port = port > 0 ? (guint16)port : 443;
        j->leaf = g_bytes_ref(leaf);
        j->chain = g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
        j->urls = g_ptr_array_new_with_free_func(g_free);
        j->errors = errors;
        char *text = g_strdup_printf("Checking %s's certificate…", host);
        gtk_label_set_text(GTK_LABEL(w->status), text);
        g_free(text);
        aia_fetch(j);
    }
    if (leaf)
        g_bytes_unref(leaf);
    if (u)
        g_uri_unref(u);
    return true; /* handled: not loaded unless its chain verifies */
}

static void on_load_changed(WebKitWebView *view, WebKitLoadEvent event, gpointer data)
{
    webwin *w = data;
    if (event == WEBKIT_LOAD_STARTED) {
        gtk_label_set_text(GTK_LABEL(w->status), "");
        w->editing = false;
    }
    update_buttons(w);
}

/* ---- Downloads ----
 *
 * WebKit writes a download to a file of its own beside its destination and
 * deletes that file when the download fails or is cancelled, and WebKit 6.0
 * has no way to resume one.  So each download's file is given a second name
 * (a hard link, path.part) as soon as it is there: WebKit's deleting leaves
 * the bytes so far under that name.  Resume asks the server for the rest
 * with a Range request of our own (and If-Range, so a file that changed
 * comes whole again), with the page's cookies and this run's sign-ins, and
 * adds it to them; a server that doesn't take ranges gets a new WebKit
 * download instead (the Swift side decides, from what failure reports). */

static webdl *dl_of(int id) { return g_hash_table_lookup(web.downloads, GINT_TO_POINTER(id)); }

static int dl_id(WebKitDownload *d) { return GPOINTER_TO_INT(g_object_get_data(G_OBJECT(d), "bb-dl")); }

static goffset file_size(const char *path)
{
    struct stat st;
    return path && stat(path, &st) == 0 ? (goffset)st.st_size : -1;
}

/* WebKit's file (the one other file in the download's own folder) given
 * the second name, once it is there. */
static void link_partial(webdl *x)
{
    if (x->linked || !x->path || !x->partial)
        return;
    char *folder = g_path_get_dirname(x->path), *name = g_path_get_basename(x->path),
         *part = g_path_get_basename(x->partial);
    DIR *dir = opendir(folder);
    struct dirent *e;
    while (dir && !x->linked && (e = readdir(dir))) {
        if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2])))
            continue;
        if (strcmp(e->d_name, name) == 0 || strcmp(e->d_name, part) == 0)
            continue;
        char *file = g_build_filename(folder, e->d_name, NULL);
        if (link(file, x->partial) == 0)
            x->linked = true;
        g_free(file);
    }
    if (dir)
        closedir(dir);
    g_free(part);
    g_free(name);
    g_free(folder);
}

/* The server's validator for If-Range when it takes ranges: a strong ETag,
 * else Last-Modified; NULL if it doesn't (g_free it). */
static char *range_validator(SoupMessageHeaders *headers)
{
    if (!headers)
        return NULL;
    const char *ranges = soup_message_headers_get_list(headers, "Accept-Ranges");
    if (!ranges || !soup_header_contains(ranges, "bytes"))
        return NULL;
    const char *etag = soup_message_headers_get_one(headers, "ETag");
    if (etag && *etag && !g_str_has_prefix(etag, "W/"))
        return g_strdup(etag);
    const char *modified = soup_message_headers_get_one(headers, "Last-Modified");
    return modified && *modified ? g_strdup(modified) : NULL;
}

/* A download stopped: why, and what is kept to go on with it. */
static void dl_failed(webdl *x, const char *why, const char *validator)
{
    x->failed = true;
    goffset kept = x->linked || !x->download ? file_size(x->partial) : -1;
    if (kept <= 0 && x->partial) {
        unlink(x->partial);
        kept = 0;
    }
    g_printerr("web: download %d stopped (%s), %" G_GOFFSET_FORMAT " bytes kept%s\n", x->id, why, kept,
               validator ? ", the server takes ranges" : "");
    emit(BBWEB_FAILED, x->win, x->id, why, kept > 0 ? x->partial : NULL, kept > 0 ? validator : NULL, kept);
}

static gboolean on_decide_destination(WebKitDownload *d, char *suggested, gpointer data)
{
    WebKitWebView *view = webkit_download_get_web_view(d);
    webwin *w = view ? win_of_view(view) : NULL;
    webdl *x = dl_of(dl_id(d));
    if (w && x)
        x->win = w->id;
    const char *uri = webkit_uri_request_get_uri(webkit_download_get_request(d));
    /* The Swift side sets the destination, now or once the person says so. */
    emit(BBWEB_DOWNLOAD, x ? x->win : 0, dl_id(d), uri, suggested, NULL, 0);
    return true;
}

static void on_created_destination(WebKitDownload *d, char *destination, gpointer data)
{
    webdl *x = dl_of(dl_id(d));
    if (x)
        link_partial(x);
}

static void on_received(WebKitDownload *d, guint64 length, gpointer data)
{
    webdl *x = dl_of(dl_id(d));
    if (x)
        link_partial(x);
    char fraction[32];
    g_ascii_formatd(fraction, sizeof fraction, "%.4f", webkit_download_get_estimated_progress(d));
    emit(BBWEB_PROGRESS, 0, dl_id(d), fraction, NULL, NULL, (int64_t)webkit_download_get_received_data_length(d));
}

static void on_failed(WebKitDownload *d, GError *error, gpointer data)
{
    webdl *x = dl_of(dl_id(d));
    if (!x)
        return;
    WebKitURIResponse *response = webkit_download_get_response(d);
    char *validator = response ? range_validator(webkit_uri_response_get_http_headers(response)) : NULL;
    dl_failed(x,
              g_error_matches(error, WEBKIT_DOWNLOAD_ERROR, WEBKIT_DOWNLOAD_ERROR_CANCELLED_BY_USER) ? "Cancelled"
                                                                                                    : error->message,
              validator);
    g_free(validator);
}

static void on_finished(WebKitDownload *d, gpointer data)
{
    int id = dl_id(d);
    webdl *x = dl_of(id);
    if (x && !x->failed) {
        /* WebKit calls a download whose connection closed before its
         * Content-Length finished: shorter than the server said is broken,
         * its bytes kept to resume. */
        WebKitURIResponse *response = webkit_download_get_response(d);
        guint64 expected = response ? webkit_uri_response_get_content_length(response) : 0;
        goffset got = file_size(x->path);
        if (x->partial && expected > 0 && got >= 0 && (guint64)got < expected) {
            unlink(x->partial);
            x->linked = rename(x->path, x->partial) == 0;
            char *validator = range_validator(webkit_uri_response_get_http_headers(response));
            dl_failed(x, "The connection was lost before all of it came", validator);
            g_free(validator);
        } else {
            if (x->partial)
                unlink(x->partial);
            emit(BBWEB_FINISHED, 0, id, NULL, NULL, NULL, 0);
        }
    }
    g_hash_table_remove(web.downloads, GINT_TO_POINTER(id));
}

static void dl_free(gpointer p)
{
    webdl *x = p;
    if (x->download)
        g_object_unref(x->download);
    g_clear_object(&x->msg);
    g_clear_object(&x->cancel);
    g_clear_object(&x->in);
    g_clear_object(&x->out);
    g_free(x->path);
    g_free(x->partial);
    g_free(x->uri);
    g_free(x->validator);
    g_free(x);
}

static webdl *dl_new(void)
{
    webdl *x = g_new0(webdl, 1);
    x->id = ++web.next_dl;
    g_hash_table_insert(web.downloads, GINT_TO_POINTER(x->id), x);
    return x;
}

static void on_download_started(WebKitNetworkSession *session, WebKitDownload *d, gpointer data)
{
    if (dl_id(d))
        return;
    webdl *x = dl_new();
    x->download = g_object_ref(d);
    g_object_set_data(G_OBJECT(d), "bb-dl", GINT_TO_POINTER(x->id));
    g_signal_connect(d, "decide-destination", G_CALLBACK(on_decide_destination), NULL);
    g_signal_connect(d, "created-destination", G_CALLBACK(on_created_destination), NULL);
    g_signal_connect(d, "received-data", G_CALLBACK(on_received), NULL);
    g_signal_connect(d, "failed", G_CALLBACK(on_failed), NULL);
    g_signal_connect(d, "finished", G_CALLBACK(on_finished), NULL);
}

void bbweb_download_destination(int dl, const char *path)
{
    webdl *x = dl_of(dl);
    if (!x || !path || !x->download)
        return;
    g_free(x->path);
    g_free(x->partial);
    x->path = g_strdup(path);
    x->partial = g_strconcat(path, ".part", NULL);
    x->linked = false;
    unlink(x->partial); /* a restart's old bytes */
    webkit_download_set_allow_overwrite(x->download, true);
    webkit_download_set_destination(x->download, path);
}

void bbweb_download_cancel(int dl)
{
    webdl *x = dl_of(dl);
    if (x && x->download)
        webkit_download_cancel(x->download);
    else if (x && x->cancel)
        g_cancellable_cancel(x->cancel);
}

int bbweb_download_start(int win, const char *uri)
{
    if (!web.ready || !uri)
        return 0;
    WebKitDownload *d = webkit_network_session_download_uri(web.session, uri);
    if (!d)
        return 0;
    on_download_started(web.session, d, NULL);
    webdl *x = dl_of(dl_id(d));
    if (x)
        x->win = win;
    g_object_unref(d);
    return x ? x->id : 0;
}

/* ---- A broken download's rest, by a request of our own ---- */

static void resume_read(GObject *o, GAsyncResult *r, gpointer data);

/* Our request ended: its bytes there (the file whole) or not. */
static void resume_end(webdl *x, const char *why)
{
    if (x->out)
        g_output_stream_close(x->out, NULL, NULL);
    if (why) {
        dl_failed(x, why, x->validator);
    } else if (rename(x->partial, x->path) == 0) {
        g_printerr("web: download %d: the rest came, %" G_GOFFSET_FORMAT " bytes in all\n", x->id, x->offset + x->got);
        emit(BBWEB_FINISHED, x->win, x->id, NULL, NULL, NULL, 0);
    } else {
        dl_failed(x, "The file could not be put in place", NULL);
    }
    g_hash_table_remove(web.downloads, GINT_TO_POINTER(x->id));
}

static void resume_error(webdl *x, GError *error, const char *fallback)
{
    bool cancelled = g_cancellable_is_cancelled(x->cancel) || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    resume_end(x, cancelled ? "Cancelled" : error ? error->message : fallback);
}

static void resume_read(GObject *o, GAsyncResult *r, gpointer data)
{
    webdl *x = data;
    GError *error = NULL;
    GBytes *part = g_input_stream_read_bytes_finish(G_INPUT_STREAM(o), r, &error);
    if (!part) {
        resume_error(x, error, "read failed");
        g_clear_error(&error);
        return;
    }
    gsize n = g_bytes_get_size(part);
    if (n == 0) {
        g_bytes_unref(part);
        if (x->total > 0 && x->offset + x->got < x->total)
            return resume_end(x, "The connection was lost");
        return resume_end(x, NULL);
    }
    bool written = g_output_stream_write_all(x->out, g_bytes_get_data(part, NULL), n, NULL, x->cancel, &error);
    g_bytes_unref(part);
    if (!written) {
        resume_error(x, error, "write failed");
        g_clear_error(&error);
        return;
    }
    x->got += (goffset)n;
    char fraction[32];
    g_ascii_formatd(fraction, sizeof fraction, "%.4f",
                    x->total > 0 ? (double)(x->offset + x->got) / (double)x->total : 0.0);
    emit(BBWEB_PROGRESS, x->win, x->id, fraction, NULL, NULL, (int64_t)(x->offset + x->got));
    g_input_stream_read_bytes_async(x->in, 65536, G_PRIORITY_DEFAULT, x->cancel, resume_read, x);
}

static void resume_sent(GObject *o, GAsyncResult *r, gpointer data)
{
    webdl *x = data;
    GError *error = NULL;
    x->in = soup_session_send_finish(SOUP_SESSION(o), r, &error);
    if (!x->in) {
        resume_error(x, error, "not fetched");
        g_clear_error(&error);
        return;
    }
    guint status = soup_message_get_status(x->msg);
    SoupMessageHeaders *headers = soup_message_get_response_headers(x->msg);
    GFile *file = g_file_new_for_path(x->partial);
    goffset start = -1, end = -1, total = -1;
    if (status == SOUP_STATUS_PARTIAL_CONTENT && soup_message_headers_get_content_range(headers, &start, &end, &total) &&
        start == x->offset) {
        /* The rest: added to what is there. */
        g_printerr("web: download %d: the server sends the rest from byte %" G_GOFFSET_FORMAT "\n", x->id, start);
        x->out = G_OUTPUT_STREAM(g_file_append_to(file, G_FILE_CREATE_NONE, x->cancel, &error));
        x->total = total;
    } else if (status == SOUP_STATUS_OK) {
        /* No ranges after all, or the file changed: all of it again. */
        g_printerr("web: download %d: the server sends the whole file again\n", x->id);
        x->out = G_OUTPUT_STREAM(g_file_replace(file, NULL, false, G_FILE_CREATE_NONE, x->cancel, &error));
        x->offset = 0;
        x->total = soup_message_headers_get_content_length(headers);
        g_free(x->validator);
        x->validator = range_validator(headers);
    } else {
        g_object_unref(file);
        const char *reason = soup_message_get_reason_phrase(x->msg);
        char *why = g_strdup_printf("The server answered %u%s%s", status, reason ? " " : "", reason ? reason : "");
        resume_end(x, why);
        g_free(why);
        return;
    }
    g_object_unref(file);
    if (!x->out) {
        resume_error(x, error, "could not write");
        g_clear_error(&error);
        return;
    }
    g_input_stream_read_bytes_async(x->in, 65536, G_PRIORITY_DEFAULT, x->cancel, resume_read, x);
}

/* This run's sign-in for the server, as the page signed in. */
static gboolean resume_authenticate(SoupMessage *m, SoupAuth *auth, gboolean retrying, gpointer data)
{
    if (retrying)
        return false;
    char *key = g_strconcat(soup_auth_get_authority(auth), "\n", soup_auth_get_realm(auth), NULL);
    const char *kept = g_hash_table_lookup(web.credentials, key);
    g_free(key);
    const char *nl = kept ? strchr(kept, '\n') : NULL;
    if (!nl)
        return false;
    char *user = g_strndup(kept, (gsize)(nl - kept));
    soup_auth_authenticate(auth, user, nl + 1);
    g_free(user);
    return true;
}

/* A leaf whose chain gtkweb.c completed and verified (above) for this host. */
static gboolean resume_accept_certificate(SoupMessage *m, GTlsCertificate *certificate, GTlsCertificateFlags errors,
                                          gpointer data)
{
    if (errors != G_TLS_CERTIFICATE_UNKNOWN_CA)
        return false;
    GBytes *leaf = cert_der(certificate);
    char *key = leaf ? allowed_key(g_uri_get_host(soup_message_get_uri(m)), leaf) : NULL;
    bool ok = key && g_hash_table_contains(web.allowed, key);
    g_free(key);
    if (leaf)
        g_bytes_unref(leaf);
    return ok;
}

static void resume_cookies(GObject *o, GAsyncResult *r, gpointer data)
{
    webdl *x = data;
    GList *cookies = webkit_cookie_manager_get_cookies_finish(WEBKIT_COOKIE_MANAGER(o), r, NULL);
    if (cookies) {
        GSList *list = NULL;
        for (GList *c = cookies; c; c = c->next)
            list = g_slist_prepend(list, c->data);
        list = g_slist_reverse(list);
        char *header = soup_cookies_to_cookie_header(list);
        if (header && *header)
            soup_message_headers_replace(soup_message_get_request_headers(x->msg), "Cookie", header);
        g_free(header);
        g_slist_free(list);
        g_list_free_full(cookies, (GDestroyNotify)soup_cookie_free);
    }
    if (g_cancellable_is_cancelled(x->cancel))
        return resume_end(x, "Cancelled");
    soup_session_send_async(web.resumer, x->msg, G_PRIORITY_DEFAULT, x->cancel, resume_sent, x);
}

int bbweb_download_resume(int win, const char *uri, const char *path, const char *partial, const char *validator)
{
    goffset have = file_size(partial);
    if (!web.ready || !uri || !path || have <= 0)
        return 0;
    SoupMessage *m = soup_message_new("GET", uri);
    if (!m)
        return 0;
    if (!web.resumer)
        web.resumer = soup_session_new_with_options("timeout", 60, "idle-timeout", 60, "tls-database", trust_store(), NULL);
    webdl *x = dl_new();
    x->win = win;
    x->uri = g_strdup(uri);
    x->path = g_strdup(path);
    x->partial = g_strdup(partial);
    x->validator = g_strdup(validator);
    x->offset = have;
    x->msg = m;
    x->cancel = g_cancellable_new();
    SoupMessageHeaders *h = soup_message_get_request_headers(m);
    soup_message_headers_set_range(h, have, -1);
    if (validator)
        soup_message_headers_replace(h, "If-Range", validator);
    webwin *w = win_of(win);
    if (w)
        soup_message_headers_replace(
            h, "User-Agent", webkit_settings_get_user_agent(webkit_web_view_get_settings(WEBKIT_WEB_VIEW(w->view))));
    g_signal_connect(m, "authenticate", G_CALLBACK(resume_authenticate), NULL);
    g_signal_connect(m, "accept-certificate", G_CALLBACK(resume_accept_certificate), NULL);
    g_printerr("web: download %d: asking for the rest of %s after %" G_GOFFSET_FORMAT " bytes\n", x->id, uri, have);
    /* With the page's cookies, as WebKit would send them. */
    webkit_cookie_manager_get_cookies(webkit_network_session_get_cookie_manager(web.session), uri, x->cancel,
                                      resume_cookies, x);
    return x->id;
}

/* ---- The window ---- */

static void on_back(GtkButton *b, gpointer data) { webkit_web_view_go_back(WEBKIT_WEB_VIEW(((webwin *)data)->view)); }
static void on_forward(GtkButton *b, gpointer data)
{
    webkit_web_view_go_forward(WEBKIT_WEB_VIEW(((webwin *)data)->view));
}
static void on_reload(GtkButton *b, gpointer data)
{
    WebKitWebView *v = WEBKIT_WEB_VIEW(((webwin *)data)->view);
    if (webkit_web_view_is_loading(v))
        webkit_web_view_stop_loading(v);
    else
        webkit_web_view_reload(v);
}

/* ---- Keys ----
 *
 * Ctrl+Shift+O opens another Get Software window, once a press (a held
 * key's repeats are not more presses; gtkshell.c says why).  Back and
 * Forward: Alt+Left and Alt+Right, as GNOME's browsers, and Ctrl+Left and
 * Ctrl+Right; in a text field of the page Ctrl+Left still moves by a word
 * (below). */

/* Ctrl+Shift+O once a press, in every window of the process (the shell's
 * too): a held key repeats, and the window it opens may take the focus
 * while it is held, so the repeats reach that window as presses of its own.
 * One latch for all, let go when the O comes up anywhere, or when no press
 * came for a second (its release went elsewhere).  The second is the
 * events' own time, not when they are handled: opening a window can keep
 * the loop a second or more, and the repeats queued meanwhile (on Wayland
 * GTK makes them itself) are still the same press. */
static uint32_t o_last;
static bool o_down;

bool bbweb_new_window_key(unsigned int keyval, unsigned int state, uint32_t time, bool pressed)
{
    if (keyval != GDK_KEY_O && keyval != GDK_KEY_o)
        return false;
    if (!pressed) {
        o_down = false;
        return false;
    }
    GdkModifierType mods = state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_ALT_MASK | GDK_SUPER_MASK);
    if (mods != (GDK_CONTROL_MASK | GDK_SHIFT_MASK))
        return false;
    if (!time)
        time = (uint32_t)(g_get_monotonic_time() / 1000);
    bool repeat = o_down && (uint32_t)(time - o_last) < 1000;
    o_last = time;
    o_down = true;
    if (repeat)
        g_printerr("web: Ctrl+Shift+O held: no more windows\n");
    return !repeat;
}

static gboolean on_web_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    webwin *w = data;
    GdkModifierType mods = state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_ALT_MASK | GDK_SUPER_MASK);
    if ((keyval != GDK_KEY_O && keyval != GDK_KEY_o) || mods != (GDK_CONTROL_MASK | GDK_SHIFT_MASK))
        return false;
    if (bbweb_new_window_key(keyval, state, gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(c)), true))
        emit(BBWEB_NEW_WINDOW, w->id, 0, NULL, NULL, NULL, 0);
    return true;
}

static void on_web_key_up(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    bbweb_new_window_key(keyval, state, gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(c)), false);
}

/* Whether the page's focus is in something typed in: a script of ours in
 * every page says so as the focus moves (a frame counts, its own focus
 * unseen).  WebKitWebView takes every key before the window's bubble
 * phase, so Back and Forward are taken in the capture phase, but not from
 * a text field of the page or of the window. */
static const char editing_script[] =
    "(function(){var k=/^(button|checkbox|radio|submit|reset|image|file|range|color)$/i;"
    "function s(){var e=document.activeElement,t=!!e&&(e.isContentEditable||e.tagName=='TEXTAREA'||"
    "e.tagName=='SELECT'||e.tagName=='IFRAME'||(e.tagName=='INPUT'&&!k.test(e.type)));"
    "try{window.webkit.messageHandlers.bbEditing.postMessage(t)}catch(x){}}"
    "document.addEventListener('focusin',s,true);"
    "document.addEventListener('focusout',function(){setTimeout(s,0)},true);})();";

static void on_editing(WebKitUserContentManager *m, JSCValue *value, gpointer data)
{
    ((webwin *)data)->editing = jsc_value_to_boolean(value);
}

static bool go_by_key(webwin *w, bool back)
{
    WebKitWebView *view = WEBKIT_WEB_VIEW(w->view);
    if (back ? !webkit_web_view_can_go_back(view) : !webkit_web_view_can_go_forward(view))
        return false;
    g_printerr("web: %s by key\n", back ? "Back" : "Forward");
    if (back)
        webkit_web_view_go_back(view);
    else
        webkit_web_view_go_forward(view);
    return true;
}

static gboolean on_nav_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    webwin *w = data;
    bool left = keyval == GDK_KEY_Left || keyval == GDK_KEY_KP_Left;
    bool right = keyval == GDK_KEY_Right || keyval == GDK_KEY_KP_Right;
    GdkModifierType mods = state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_ALT_MASK | GDK_SUPER_MASK);
    if ((!left && !right) || (mods != GDK_ALT_MASK && mods != GDK_CONTROL_MASK))
        return false;
    GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(w->win));
    if (focus && GTK_IS_EDITABLE(focus))
        return false;
    if (focus && (focus == w->view || gtk_widget_is_ancestor(focus, w->view)) && w->editing) {
        g_printerr("web: %s left to the page's text field\n", mods == GDK_ALT_MASK ? "Alt+arrow" : "Ctrl+arrow");
        return false;
    }
    return go_by_key(w, left);
}

static void add_keys(webwin *w)
{
    GtkEventController *o = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(o, GTK_PHASE_CAPTURE);
    g_signal_connect(o, "key-pressed", G_CALLBACK(on_web_key), w);
    g_signal_connect(o, "key-released", G_CALLBACK(on_web_key_up), NULL);
    gtk_widget_add_controller(w->win, o);
    g_signal_connect(o, "key-pressed", G_CALLBACK(on_nav_key), w);
}

/* ---- Ctrl+L's Go to Address ---- */

static void prompt_close(webwin *w)
{
    if (w->prompt) {
        GtkWidget *p = w->prompt;
        w->prompt = NULL;
        gtk_window_destroy(GTK_WINDOW(p));
    }
    gtk_widget_grab_focus(w->view);
}

static void on_prompt_go(GtkWidget *widget, gpointer data)
{
    webwin *w = data;
    GtkWidget *entry = w->prompt ? g_object_get_data(G_OBJECT(w->prompt), "bb-entry") : NULL;
    char *text = entry ? g_strdup(gtk_editable_get_text(GTK_EDITABLE(entry))) : NULL;
    prompt_close(w);
    if (text && *text)
        emit(BBWEB_ADDRESS, w->id, 0, text, NULL, NULL, 0);
    g_free(text);
}

static void on_prompt_cancel(GtkWidget *widget, gpointer data) { prompt_close(data); }

static gboolean on_prompt_close_request(GtkWindow *gw, gpointer data)
{
    webwin *w = data;
    w->prompt = NULL;
    return false;
}

static gboolean prompt_escape(GtkWidget *widget, GVariant *args, gpointer data)
{
    prompt_close(data);
    return true;
}

/* A small window over this one asking for an address (the address bar
 * itself only shows where the page is). */
static gboolean go_to_address(GtkWidget *widget, GVariant *args, gpointer data)
{
    webwin *w = data;
    if (w->prompt) {
        gtk_window_present(GTK_WINDOW(w->prompt));
        return true;
    }
    GtkWidget *p = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(p), "Go to Address");
    gtk_window_set_transient_for(GTK_WINDOW(p), GTK_WINDOW(w->win));
    gtk_window_set_modal(GTK_WINDOW(p), true);
    gtk_window_set_resizable(GTK_WINDOW(p), false);
    gtk_window_set_default_size(GTK_WINDOW(p), 480, -1);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(box, "bb-web-prompt");
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "macintoshgarden.org");
    gtk_entry_set_input_purpose(GTK_ENTRY(entry), GTK_INPUT_PURPOSE_URL);
    const char *uri = webkit_web_view_get_uri(WEBKIT_WEB_VIEW(w->view));
    if (uri && !g_str_has_prefix(uri, "about:"))
        gtk_editable_set_text(GTK_EDITABLE(entry), uri);
    g_signal_connect(entry, "activate", G_CALLBACK(on_prompt_go), w);
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    GtkWidget *cancel = gtk_button_new_with_label("Cancel"), *go = gtk_button_new_with_label("Go");
    gtk_widget_add_css_class(go, "suggested-action");
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_prompt_cancel), w);
    g_signal_connect(go, "clicked", G_CALLBACK(on_prompt_go), w);
    gtk_box_append(GTK_BOX(buttons), cancel);
    gtk_box_append(GTK_BOX(buttons), go);
    gtk_box_append(GTK_BOX(box), entry);
    gtk_box_append(GTK_BOX(box), buttons);
    gtk_window_set_child(GTK_WINDOW(p), box);
    g_object_set_data(G_OBJECT(p), "bb-entry", entry);
    g_signal_connect(p, "close-request", G_CALLBACK(on_prompt_close_request), w);
    GtkEventController *keys = gtk_shortcut_controller_new();
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(keys),
                                         gtk_shortcut_new(gtk_shortcut_trigger_parse_string("Escape"),
                                                          gtk_callback_action_new(prompt_escape, w, NULL)));
    gtk_widget_add_controller(p, keys);
    w->prompt = p;
    gtk_window_present(GTK_WINDOW(p));
    gtk_widget_grab_focus(entry);
    gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
    return true;
}

/* ---- A server's sign-in ----
 *
 * WebKit's "authenticate": a Basic or Digest sign-in (anything else is
 * WebKit's own).  A password WebKit remembered (in the desktop's Secret
 * Service, libsecret's) is proposed with the request: used by itself the
 * first time, and the prompt asked only when it is refused.  The prompt's
 * words are the Swift side's (BBWEB_AUTH, bbweb_auth_prompt); a password to
 * remember is given to WebKit as permanent, which keeps it once the server
 * takes it.  What a page signed in with is also kept in memory for this run,
 * for a broken download's own request. */

static void auth_next(webwin *w);

static void keep_credential(const char *host, guint port, const char *realm, const char *user, const char *password)
{
    g_hash_table_replace(web.credentials, g_strdup_printf("%s:%u\n%s", host, port, realm ? realm : ""),
                         g_strconcat(user ? user : "", "\n", password ? password : "", NULL));
}

static void on_auth_cancelled(WebKitAuthenticationRequest *request, gpointer data);

static void auth_forget(webwin *w, WebKitAuthenticationRequest *request)
{
    g_signal_handlers_disconnect_by_func(request, on_auth_cancelled, w);
    g_object_unref(request);
}

/* The prompt closed, and the request answered (ok: with what was typed). */
static void auth_finish(webwin *w, bool ok)
{
    WebKitAuthenticationRequest *request = w->auth_request;
    if (!request)
        return;
    w->auth_request = NULL;
    if (ok && w->auth) {
        const char *user = gtk_editable_get_text(GTK_EDITABLE(w->auth_user));
        const char *password = gtk_editable_get_text(GTK_EDITABLE(w->auth_password));
        bool remember = gtk_widget_get_visible(w->auth_remember) &&
                        gtk_check_button_get_active(GTK_CHECK_BUTTON(w->auth_remember));
        WebKitCredential *c = webkit_credential_new(
            user, password, remember ? WEBKIT_CREDENTIAL_PERSISTENCE_PERMANENT : WEBKIT_CREDENTIAL_PERSISTENCE_FOR_SESSION);
        keep_credential(webkit_authentication_request_get_host(request), webkit_authentication_request_get_port(request),
                        webkit_authentication_request_get_realm(request), user, password);
        webkit_authentication_request_authenticate(request, c);
        webkit_credential_free(c);
        if (remember)
            g_printerr("web: remembered the password for %s (%s)\n", w->auth_host, w->auth_realm);
    } else {
        /* Go on without: the server's own refusal page shows. */
        webkit_authentication_request_authenticate(request, NULL);
        g_printerr("web: sign-in to %s cancelled\n", w->auth_host);
    }
    auth_forget(w, request);
    if (w->auth) {
        GtkWidget *p = w->auth;
        w->auth = NULL;
        gtk_window_destroy(GTK_WINDOW(p));
    }
    g_clear_pointer(&w->auth_text, g_free);
    g_clear_pointer(&w->auth_host, g_free);
    g_clear_pointer(&w->auth_realm, g_free);
    auth_next(w);
}

static void on_auth_cancelled(WebKitAuthenticationRequest *request, gpointer data)
{
    webwin *w = data;
    if (request == w->auth_request) {
        /* WebKit gave it up (the page went elsewhere): the prompt goes. */
        w->auth_request = NULL;
        auth_forget(w, request);
        if (w->auth) {
            GtkWidget *p = w->auth;
            w->auth = NULL;
            gtk_window_destroy(GTK_WINDOW(p));
        }
        g_clear_pointer(&w->auth_text, g_free);
        auth_next(w);
    } else if (g_queue_remove(w->auth_waiting, request)) {
        auth_forget(w, request);
    }
}

static void on_auth_ok(GtkWidget *widget, gpointer data) { auth_finish(data, true); }
static void on_auth_cancel(GtkWidget *widget, gpointer data) { auth_finish(data, false); }

static gboolean on_auth_close_request(GtkWindow *gw, gpointer data)
{
    webwin *w = data;
    w->auth = NULL; /* being destroyed */
    auth_finish(w, false);
    return false;
}

static gboolean auth_escape(GtkWidget *widget, GVariant *args, gpointer data)
{
    auth_finish(data, false);
    return true;
}

/* The next request waiting: answered with WebKit's remembered password,
 * or asked about. */
static void auth_next(webwin *w)
{
    while (!w->auth_request && !g_queue_is_empty(w->auth_waiting)) {
        WebKitAuthenticationRequest *request = g_queue_pop_head(w->auth_waiting);
        const char *host = webkit_authentication_request_get_host(request);
        const char *realm = webkit_authentication_request_get_realm(request);
        WebKitCredential *proposed = webkit_authentication_request_get_proposed_credential(request);
        bool retry = webkit_authentication_request_is_retry(request);
        if (!retry && proposed && webkit_credential_has_password(proposed)) {
            keep_credential(host, webkit_authentication_request_get_port(request), realm,
                            webkit_credential_get_username(proposed), webkit_credential_get_password(proposed));
            webkit_authentication_request_authenticate(request, proposed);
            g_printerr("web: used the remembered password for %s (%s)\n", host, realm ? realm : "");
            webkit_credential_free(proposed);
            auth_forget(w, request);
            continue;
        }
        WebKitSecurityOrigin *origin = webkit_authentication_request_get_security_origin(request);
        const char *protocol = origin ? webkit_security_origin_get_protocol(origin) : NULL;
        int flags = (protocol && strcmp(protocol, "https") == 0 ? BBWEB_AUTH_SECURE : 0) |
                    (webkit_authentication_request_get_scheme(request) == WEBKIT_AUTHENTICATION_SCHEME_HTTP_DIGEST
                         ? BBWEB_AUTH_DIGEST
                         : 0) |
                    (retry ? BBWEB_AUTH_RETRY : 0) |
                    (webkit_authentication_request_can_save_credentials(request) ? BBWEB_AUTH_CAN_SAVE : 0) |
                    (proposed && webkit_credential_has_password(proposed) ? BBWEB_AUTH_SAVED : 0);
        if (origin)
            webkit_security_origin_unref(origin);
        w->auth_request = request;
        w->auth_host = g_strdup(host);
        w->auth_realm = g_strdup(realm ? realm : "");
        g_printerr("web: asked to sign in to %s (%s)%s\n", host, w->auth_realm, retry ? " again" : "");
        emit(BBWEB_AUTH, w->id, 0, host, w->auth_realm,
             proposed ? webkit_credential_get_username(proposed) : NULL, flags);
        if (proposed)
            webkit_credential_free(proposed);
        if (!w->auth) /* the handler showed nothing */
            auth_finish(w, false);
    }
}

static gboolean on_authenticate(WebKitWebView *view, WebKitAuthenticationRequest *request, gpointer data)
{
    webwin *w = data;
    WebKitAuthenticationScheme scheme = webkit_authentication_request_get_scheme(request);
    if ((scheme != WEBKIT_AUTHENTICATION_SCHEME_DEFAULT && scheme != WEBKIT_AUTHENTICATION_SCHEME_HTTP_BASIC &&
         scheme != WEBKIT_AUTHENTICATION_SCHEME_HTTP_DIGEST) ||
        webkit_authentication_request_is_for_proxy(request))
        return false;
    g_object_ref(request);
    g_signal_connect(request, "cancelled", G_CALLBACK(on_auth_cancelled), w);
    g_queue_push_tail(w->auth_waiting, request);
    auth_next(w);
    return true;
}

void bbweb_auth_prompt(int win, const char *title, const char *message, const char *user, bool can_save, bool saved)
{
    webwin *w = win_of(win);
    if (!w || !w->auth_request || w->auth)
        return;
    GtkWidget *p = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(p), title);
    gtk_window_set_transient_for(GTK_WINDOW(p), GTK_WINDOW(w->win));
    gtk_window_set_modal(GTK_WINDOW(p), true);
    gtk_window_set_resizable(GTK_WINDOW(p), false);
    gtk_window_set_default_size(GTK_WINDOW(p), 420, -1);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(box, "bb-web-prompt");
    GtkWidget *heading = gtk_label_new(title);
    gtk_widget_add_css_class(heading, "title-4");
    gtk_label_set_xalign(GTK_LABEL(heading), 0);
    GtkWidget *words = gtk_label_new(message);
    gtk_label_set_wrap(GTK_LABEL(words), true);
    gtk_label_set_max_width_chars(GTK_LABEL(words), 50);
    gtk_label_set_xalign(GTK_LABEL(words), 0);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    GtkWidget *user_label = gtk_label_new("User name"), *password_label = gtk_label_new("Password");
    gtk_label_set_xalign(GTK_LABEL(user_label), 1);
    gtk_label_set_xalign(GTK_LABEL(password_label), 1);
    w->auth_user = gtk_entry_new();
    gtk_widget_set_hexpand(w->auth_user, true);
    gtk_editable_set_text(GTK_EDITABLE(w->auth_user), user ? user : "");
    w->auth_password = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(w->auth_password), true);
    g_signal_connect(w->auth_user, "activate", G_CALLBACK(on_auth_ok), w);
    g_signal_connect(w->auth_password, "activate", G_CALLBACK(on_auth_ok), w);
    gtk_grid_attach(GTK_GRID(grid), user_label, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), w->auth_user, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), password_label, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), w->auth_password, 1, 1, 1, 1);
    w->auth_remember = gtk_check_button_new_with_label("Remember this password in the keyring");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(w->auth_remember), saved);
    gtk_widget_set_visible(w->auth_remember, can_save);
    GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    GtkWidget *cancel = gtk_button_new_with_label("Cancel"), *ok = gtk_button_new_with_label("Sign In");
    gtk_widget_add_css_class(ok, "suggested-action");
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_auth_cancel), w);
    g_signal_connect(ok, "clicked", G_CALLBACK(on_auth_ok), w);
    gtk_box_append(GTK_BOX(buttons), cancel);
    gtk_box_append(GTK_BOX(buttons), ok);
    gtk_box_append(GTK_BOX(box), heading);
    gtk_box_append(GTK_BOX(box), words);
    gtk_box_append(GTK_BOX(box), grid);
    gtk_box_append(GTK_BOX(box), w->auth_remember);
    gtk_box_append(GTK_BOX(box), buttons);
    gtk_window_set_child(GTK_WINDOW(p), box);
    g_signal_connect(p, "close-request", G_CALLBACK(on_auth_close_request), w);
    GtkEventController *keys = gtk_shortcut_controller_new();
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(keys),
                                         gtk_shortcut_new(gtk_shortcut_trigger_parse_string("Escape"),
                                                          gtk_callback_action_new(auth_escape, w, NULL)));
    gtk_widget_add_controller(p, keys);
    if (w->prompt)
        prompt_close(w);
    w->auth = p;
    g_free(w->auth_text);
    w->auth_text = g_strconcat(title, "\n", message, NULL);
    gtk_window_present(GTK_WINDOW(p));
    gtk_widget_grab_focus(user && *user ? w->auth_password : w->auth_user);
}

char *bbweb_auth_text(int win)
{
    webwin *w = win_of(win);
    return w && w->auth && w->auth_text ? g_strdup(w->auth_text) : NULL;
}

void bbweb_auth_answer(int win, const char *user, const char *password, bool remember, bool ok)
{
    webwin *w = win_of(win);
    if (!w || !w->auth)
        return;
    /* The prompt's own fields, as the person would fill them in. */
    gtk_editable_set_text(GTK_EDITABLE(w->auth_user), user ? user : "");
    gtk_editable_set_text(GTK_EDITABLE(w->auth_password), password ? password : "");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(w->auth_remember), remember);
    auth_finish(w, ok);
}

/* ---- The history's list ---- */

static void on_history_toggled(GtkToggleButton *b, gpointer data)
{
    webwin *w = data;
    bool shown = gtk_toggle_button_get_active(b);
    gtk_widget_set_visible(w->history, shown);
    if (shown)
        emit(BBWEB_HISTORY, w->id, 0, NULL, NULL, NULL, 0);
}

static void on_history_clear(GtkButton *b, gpointer data)
{
    webwin *w = data;
    emit(BBWEB_HISTORY_BUTTON, w->id, 0, "0", "clear", NULL, 0);
}

void bbweb_history_show(int win, bool shown)
{
    webwin *w = win_of(win);
    if (w)
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->downloads), shown);
}

bool bbweb_history_shown(int win)
{
    webwin *w = win_of(win);
    return w && gtk_widget_get_visible(w->history);
}

void bbweb_open_file(int win, const char *path, bool folder)
{
    webwin *w = win_of(win);
    if (!path)
        return;
    GFile *file = g_file_new_for_path(path);
    GtkFileLauncher *launcher = gtk_file_launcher_new(file);
    GtkWindow *parent = w ? GTK_WINDOW(w->win) : NULL;
    if (folder)
        gtk_file_launcher_open_containing_folder(launcher, parent, NULL, NULL, NULL);
    else
        gtk_file_launcher_launch(launcher, parent, NULL, NULL, NULL);
    g_object_unref(launcher);
    g_object_unref(file);
}

static GtkWidget *history_panel(webwin *w)
{
    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(panel, "bb-web-history");
    gtk_widget_set_size_request(panel, 340, -1);
    gtk_widget_set_hexpand(panel, false); /* its rows' expanding stays inside it */
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(head, "bb-web-history-head");
    GtkWidget *title = gtk_label_new("Downloads");
    gtk_widget_add_css_class(title, "heading");
    gtk_widget_set_hexpand(title, true);
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    GtkWidget *clear = gtk_button_new_with_label("Clear");
    gtk_widget_set_tooltip_text(clear, "Remove every download from the list");
    g_signal_connect(clear, "clicked", G_CALLBACK(on_history_clear), w);
    gtk_box_append(GTK_BOX(head), title);
    gtk_box_append(GTK_BOX(head), clear);
    w->history_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), w->history_list);
    gtk_widget_set_vexpand(scroll, true);
    gtk_box_append(GTK_BOX(panel), head);
    gtk_box_append(GTK_BOX(panel), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(panel), scroll);
    gtk_widget_set_visible(panel, false);
    return panel;
}

static void on_site(GtkButton *b, gpointer data)
{
    webwin *w = data;
    const char *uri = g_object_get_data(G_OBJECT(b), "bb-uri");
    GtkWidget *popover = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
    if (popover)
        gtk_popover_popdown(GTK_POPOVER(popover));
    if (uri)
        emit(BBWEB_ADDRESS, w->id, 0, uri, NULL, NULL, 0);
}

static void on_row_button(GtkButton *b, gpointer data)
{
    webwin *w = data;
    bool history = g_object_get_data(G_OBJECT(b), "bb-history") != NULL;
    emit(history ? BBWEB_HISTORY_BUTTON : BBWEB_BUTTON, w->id, 0, g_object_get_data(G_OBJECT(b), "bb-row"),
         g_object_get_data(G_OBJECT(b), "bb-button"), NULL, 0);
}

static gboolean on_close(GtkWindow *gw, gpointer data)
{
    webwin *w = data;
    int id = w->id;
    if (w->prompt)
        prompt_close(w);
    if (w->auth_request)
        auth_finish(w, false);
    WebKitAuthenticationRequest *waiting;
    while ((waiting = g_queue_pop_head(w->auth_waiting))) {
        webkit_authentication_request_authenticate(waiting, NULL);
        auth_forget(w, waiting);
    }
    g_queue_free(w->auth_waiting);
    w->auth_waiting = NULL;
    g_signal_handlers_disconnect_by_data(w->view, w);
    g_signal_handlers_disconnect_by_data(webkit_web_view_get_user_content_manager(WEBKIT_WEB_VIEW(w->view)), w);
    g_hash_table_remove(web.windows, GINT_TO_POINTER(id));
    emit(BBWEB_CLOSED, id, 0, NULL, NULL, NULL, 0);
    g_main_context_wakeup(NULL);
    return false; /* destroyed */
}

static GtkWidget *sites_menu(webwin *w)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    char **lines = g_strsplit(web.bookmarks ? web.bookmarks : "", "\n", -1);
    for (char **l = lines; *l; l++) {
        char **parts = g_strsplit(*l, "\t", 2);
        if (parts[0] && parts[1]) {
            GtkWidget *b = gtk_button_new_with_label(parts[0]);
            gtk_widget_add_css_class(b, "flat");
            gtk_widget_set_halign(gtk_button_get_child(GTK_BUTTON(b)), GTK_ALIGN_START);
            g_object_set_data_full(G_OBJECT(b), "bb-uri", g_strdup(parts[1]), g_free);
            g_signal_connect(b, "clicked", G_CALLBACK(on_site), w);
            gtk_box_append(GTK_BOX(box), b);
        }
        g_strfreev(parts);
    }
    g_strfreev(lines);
    GtkWidget *start = gtk_button_new_with_label("Start Page");
    gtk_widget_add_css_class(start, "flat");
    gtk_widget_set_halign(gtk_button_get_child(GTK_BUTTON(start)), GTK_ALIGN_START);
    g_object_set_data_full(G_OBJECT(start), "bb-uri", g_strdup("about:start"), g_free);
    g_signal_connect(start, "clicked", G_CALLBACK(on_site), w);
    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(box), start);
    GtkWidget *popover = gtk_popover_new();
    gtk_popover_set_child(GTK_POPOVER(popover), box);
    return popover;
}

static GtkWidget *icon_button(const char *icon, const char *tip, GCallback f, webwin *w)
{
    GtkWidget *b = gtk_button_new_from_icon_name(icon);
    gtk_widget_set_tooltip_text(b, tip);
    g_signal_connect(b, "clicked", f, w);
    return b;
}

int bbweb_window_new(bool hidden)
{
    if (!web.ready)
        return 0;
    webwin *w = g_new0(webwin, 1);
    w->id = ++web.next_win;
    w->win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(w->win), "Get Software");
    gtk_window_set_default_size(GTK_WINDOW(w->win), 1060, 780);
    gtk_widget_add_css_class(w->win, "bb-web");

    GtkWidget *bar = gtk_header_bar_new();
    w->back = icon_button("go-previous-symbolic", "Back (Alt+Left)", G_CALLBACK(on_back), w);
    w->forward = icon_button("go-next-symbolic", "Forward (Alt+Right)", G_CALLBACK(on_forward), w);
    w->reload = icon_button("view-refresh-symbolic", "Reload", G_CALLBACK(on_reload), w);
    GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(nav, "linked");
    gtk_box_append(GTK_BOX(nav), w->back);
    gtk_box_append(GTK_BOX(nav), w->forward);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(bar), nav);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(bar), w->reload);
    /* Where the page is, not a field to type in: its host (and a lock),
     * the whole address on hover; Ctrl+L asks for another. */
    w->address = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(w->address, "bb-web-address");
    w->lock = gtk_image_new_from_icon_name("channel-secure-symbolic");
    gtk_widget_add_css_class(w->lock, "dim-label");
    gtk_widget_set_visible(w->lock, false);
    w->host = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(w->host), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_selectable(GTK_LABEL(w->host), false);
    gtk_box_append(GTK_BOX(w->address), w->lock);
    gtk_box_append(GTK_BOX(w->address), w->host);
    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(bar), w->address);
    GtkWidget *sites = gtk_menu_button_new();
    gtk_menu_button_set_label(GTK_MENU_BUTTON(sites), "Sites");
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(sites), sites_menu(w));
    gtk_widget_set_tooltip_text(sites, "Classic software sites");
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), sites);
    w->downloads = gtk_toggle_button_new();
    gtk_button_set_icon_name(GTK_BUTTON(w->downloads), "folder-download-symbolic");
    gtk_widget_set_tooltip_text(w->downloads, "Downloads");
    g_signal_connect(w->downloads, "toggled", G_CALLBACK(on_history_toggled), w);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), w->downloads);
    gtk_window_set_titlebar(GTK_WINDOW(w->win), bar);

    WebKitUserContentManager *content = webkit_user_content_manager_new();
    WebKitUserScript *script = webkit_user_script_new(editing_script, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
                                                      WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, NULL, NULL);
    webkit_user_content_manager_add_script(content, script);
    webkit_user_script_unref(script);
    webkit_user_content_manager_register_script_message_handler(content, "bbEditing", NULL);
    g_signal_connect(content, "script-message-received::bbEditing", G_CALLBACK(on_editing), w);
    w->view = g_object_new(WEBKIT_TYPE_WEB_VIEW, "network-session", web.session, "user-content-manager", content, NULL);
    g_object_unref(content);
    gtk_widget_set_vexpand(w->view, true);
    g_signal_connect(w->view, "notify::uri", G_CALLBACK(on_notify), w);
    g_signal_connect(w->view, "notify::title", G_CALLBACK(on_notify), w);
    g_signal_connect(w->view, "notify::is-loading", G_CALLBACK(on_notify), w);
    g_signal_connect(w->view, "decide-policy", G_CALLBACK(on_decide), w);
    g_signal_connect(w->view, "load-failed", G_CALLBACK(on_load_failed), w);
    g_signal_connect(w->view, "load-failed-with-tls-errors", G_CALLBACK(on_tls_failed), w);
    g_signal_connect(w->view, "load-changed", G_CALLBACK(on_load_changed), w);
    g_signal_connect(w->view, "authenticate", G_CALLBACK(on_authenticate), w);
    w->auth_waiting = g_queue_new();
    gtk_widget_set_hexpand(w->view, true);
    w->history = history_panel(w);
    GtkWidget *middle = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_append(GTK_BOX(middle), w->view);
    gtk_box_append(GTK_BOX(middle), w->history);

    w->rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    w->status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(w->status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(w->status), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_add_css_class(w->status, "bb-web-status");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(box), middle);
    gtk_box_append(GTK_BOX(box), w->rows);
    gtk_box_append(GTK_BOX(box), w->status);
    gtk_window_set_child(GTK_WINDOW(w->win), box);
    g_signal_connect(w->win, "close-request", G_CALLBACK(on_close), w);

    /* Ctrl+L: an address to go to, as in a browser. */
    GtkEventController *keys = gtk_shortcut_controller_new();
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(keys),
                                         gtk_shortcut_new(gtk_shortcut_trigger_parse_string("<Control>l"),
                                                          gtk_callback_action_new(go_to_address, w, NULL)));
    gtk_widget_add_controller(w->win, keys);
    add_keys(w);

    g_hash_table_insert(web.windows, GINT_TO_POINTER(w->id), w);
    update_buttons(w);
    if (!hidden)
        gtk_window_present(GTK_WINDOW(w->win));
    else
        gtk_widget_realize(w->win);
    return w->id;
}

int bbweb_window_count(void) { return web.ready ? (int)g_hash_table_size(web.windows) : 0; }

void bbweb_load(int win, const char *uri)
{
    webwin *w = win_of(win);
    if (w && uri)
        webkit_web_view_load_uri(WEBKIT_WEB_VIEW(w->view), uri);
}

void bbweb_load_html(int win, const char *html)
{
    webwin *w = win_of(win);
    if (w && html) {
        webkit_web_view_load_html(WEBKIT_WEB_VIEW(w->view), html, NULL);
        show_address(w, NULL);
    }
}

void bbweb_status(int win, const char *text)
{
    webwin *w = win_of(win);
    if (w)
        gtk_label_set_text(GTK_LABEL(w->status), text ? text : "");
}

void bbweb_eval(int win, const char *script)
{
    webwin *w = win_of(win);
    if (w && script)
        webkit_web_view_evaluate_javascript(WEBKIT_WEB_VIEW(w->view), script, -1, NULL, NULL, NULL, NULL, NULL);
}

bool bbweb_is_loading(int win)
{
    webwin *w = win_of(win);
    return w && webkit_web_view_is_loading(WEBKIT_WEB_VIEW(w->view));
}

char *bbweb_title(int win)
{
    webwin *w = win_of(win);
    const char *title = w ? webkit_web_view_get_title(WEBKIT_WEB_VIEW(w->view)) : NULL;
    return g_strdup(title ? title : "");
}

char *bbweb_uri(int win)
{
    webwin *w = win_of(win);
    const char *uri = w ? webkit_web_view_get_uri(WEBKIT_WEB_VIEW(w->view)) : NULL;
    return g_strdup(uri ? uri : "");
}

/* ---- The rows ---- */

void bbweb_rows_begin(int win)
{
    webwin *w = win_of(win);
    if (!w)
        return;
    GtkWidget *c;
    while ((c = gtk_widget_get_first_child(w->rows)))
        gtk_box_remove(GTK_BOX(w->rows), c);
}

static void set_progress(GtkWidget *bar, double progress)
{
    gtk_widget_set_visible(bar, !isnan(progress));
    if (isnan(progress))
        return;
    if (progress < 0)
        gtk_progress_bar_pulse(GTK_PROGRESS_BAR(bar));
    else
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), progress);
}

/* A row: its words, its progress and its buttons; in the history's list
 * (history) the buttons go under the words. */
static GtkWidget *make_row(webwin *w, int id, const char *text, const char *detail, double progress,
                           const char *buttons, bool history)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(row, "bb-web-row");
    GtkWidget *outer = row;
    if (history) {
        outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_add_css_class(outer, "bb-web-row");
        gtk_widget_remove_css_class(row, "bb-web-row");
    }
    GtkWidget *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_hexpand(words, true);
    GtkWidget *line = gtk_label_new(text ? text : "");
    gtk_label_set_xalign(GTK_LABEL(line), 0);
    gtk_label_set_ellipsize(GTK_LABEL(line), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_add_css_class(line, "heading");
    g_object_set_data(G_OBJECT(outer), "bb-line", line);
    g_object_set_data(G_OBJECT(outer), "bb-id", GINT_TO_POINTER(id));
    gtk_box_append(GTK_BOX(words), line);
    if ((detail && *detail) || !history) {
        GtkWidget *d = gtk_label_new(detail ? detail : "");
        gtk_widget_set_visible(d, detail && *detail);
        g_object_set_data(G_OBJECT(outer), "bb-detail", d);
        gtk_label_set_xalign(GTK_LABEL(d), 0);
        gtk_widget_set_tooltip_text(d, detail);
        if (history) {
            gtk_label_set_wrap(GTK_LABEL(d), true);
            gtk_label_set_wrap_mode(GTK_LABEL(d), PANGO_WRAP_WORD_CHAR);
            gtk_label_set_max_width_chars(GTK_LABEL(d), 40);
        } else {
            gtk_label_set_ellipsize(GTK_LABEL(d), PANGO_ELLIPSIZE_END);
        }
        gtk_widget_add_css_class(d, "dim-label");
        gtk_widget_add_css_class(d, "caption");
        gtk_box_append(GTK_BOX(words), d);
    }
    if (history) {
        gtk_box_append(GTK_BOX(outer), words);
        gtk_box_append(GTK_BOX(outer), row);
    } else {
        gtk_box_append(GTK_BOX(row), words);
    }
    if (!history) {
        GtkWidget *bar = gtk_progress_bar_new();
        gtk_widget_set_size_request(bar, 160, -1);
        gtk_widget_set_valign(bar, GTK_ALIGN_CENTER);
        set_progress(bar, progress);
        g_object_set_data(G_OBJECT(outer), "bb-bar", bar);
        gtk_box_append(GTK_BOX(row), bar);
    }
    char *row_id = g_strdup_printf("%d", id);
    char **lines = g_strsplit(buttons ? buttons : "", "\n", -1);
    for (char **l = lines; *l; l++) {
        char **parts = g_strsplit(*l, "\t", 3);
        if (parts[0] && parts[1]) {
            /* The close button, an × at the end. */
            bool close = strcmp(parts[0], "dismiss") == 0;
            GtkWidget *b = close ? gtk_button_new_from_icon_name("window-close-symbolic") : gtk_button_new_with_label(parts[1]);
            if (close) {
                gtk_widget_add_css_class(b, "flat");
                gtk_widget_add_css_class(b, "circular");
                gtk_widget_set_tooltip_text(b, parts[1]);
            }
            gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
            if (parts[2] && strcmp(parts[2], "1") == 0)
                gtk_widget_add_css_class(b, "suggested-action");
            g_object_set_data_full(G_OBJECT(b), "bb-row", g_strdup(row_id), g_free);
            g_object_set_data_full(G_OBJECT(b), "bb-button", g_strdup(parts[0]), g_free);
            if (history)
                g_object_set_data(G_OBJECT(b), "bb-history", GINT_TO_POINTER(1));
            g_signal_connect(b, "clicked", G_CALLBACK(on_row_button), w);
            gtk_box_append(GTK_BOX(row), b);
        }
        g_strfreev(parts);
    }
    g_strfreev(lines);
    g_free(row_id);
    return outer;
}

void bbweb_row(int win, int id, const char *text, const char *detail, double progress, const char *buttons)
{
    webwin *w = win_of(win);
    if (!w)
        return;
    gtk_box_append(GTK_BOX(w->rows), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(w->rows), make_row(w, id, text, detail, progress, buttons, false));
}

void bbweb_rows_end(int win) { (void)win; }

static GtkWidget *row_of(webwin *w, int id)
{
    for (GtkWidget *c = gtk_widget_get_first_child(w->rows); c; c = gtk_widget_get_next_sibling(c))
        if (g_object_get_data(G_OBJECT(c), "bb-line") && GPOINTER_TO_INT(g_object_get_data(G_OBJECT(c), "bb-id")) == id)
            return c;
    return NULL;
}

/* A row changed where it is: the rows made again at every progress report
 * lost a click whose press and release fell on different Cancel buttons. */
bool bbweb_row_update(int win, int id, const char *text, const char *detail, double progress)
{
    webwin *w = win_of(win);
    GtkWidget *row = w ? row_of(w, id) : NULL;
    if (!row)
        return false;
    gtk_label_set_text(GTK_LABEL(g_object_get_data(G_OBJECT(row), "bb-line")), text ? text : "");
    GtkWidget *d = g_object_get_data(G_OBJECT(row), "bb-detail");
    if (d) {
        gtk_label_set_text(GTK_LABEL(d), detail ? detail : "");
        gtk_widget_set_tooltip_text(d, detail);
        gtk_widget_set_visible(d, detail && *detail);
    }
    GtkWidget *bar = g_object_get_data(G_OBJECT(row), "bb-bar");
    if (bar)
        set_progress(bar, progress);
    return true;
}

static GtkWidget *find_button(GtkWidget *w, const char *row, const char *button)
{
    for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
        const char *r = g_object_get_data(G_OBJECT(c), "bb-row"), *b = g_object_get_data(G_OBJECT(c), "bb-button");
        if (r && b && strcmp(r, row) == 0 && strcmp(b, button) == 0)
            return c;
        GtkWidget *found = find_button(c, row, button);
        if (found)
            return found;
    }
    return NULL;
}

typedef struct {
    int win;
    GtkWidget *button;
} held;

static gboolean on_held(gpointer data)
{
    held *h = data;
    webwin *w = win_of(h->win);
    if (w && gtk_widget_get_root(h->button) == GTK_ROOT(w->win) && gtk_widget_is_ancestor(h->button, w->rows))
        g_signal_emit_by_name(h->button, "clicked");
    else
        g_printerr("web: the button went while it was held: no click\n");
    g_object_unref(h->button);
    g_free(h);
    return G_SOURCE_REMOVE;
}

bool bbweb_hold_press(int win, int id, const char *button, int ms)
{
    webwin *w = win_of(win);
    char *row = g_strdup_printf("%d", id);
    GtkWidget *b = w ? find_button(w->rows, row, button) : NULL;
    g_free(row);
    if (!b)
        return false;
    held *h = g_new0(held, 1);
    h->win = win;
    h->button = g_object_ref(b);
    g_timeout_add(ms < 0 ? 0 : (guint)ms, on_held, h);
    return true;
}

void bbweb_close(int win)
{
    webwin *w = win_of(win);
    if (w)
        gtk_window_close(GTK_WINDOW(w->win));
}

void bbweb_history_begin(int win)
{
    webwin *w = win_of(win);
    if (!w)
        return;
    GtkWidget *c;
    while ((c = gtk_widget_get_first_child(w->history_list)))
        gtk_box_remove(GTK_BOX(w->history_list), c);
}

void bbweb_history_row(int win, int id, const char *text, const char *detail, const char *buttons)
{
    webwin *w = win_of(win);
    if (!w)
        return;
    if (gtk_widget_get_first_child(w->history_list))
        gtk_box_append(GTK_BOX(w->history_list), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(w->history_list), make_row(w, id, text, detail, NAN, buttons, true));
}

void bbweb_history_end(int win)
{
    webwin *w = win_of(win);
    if (!w || gtk_widget_get_first_child(w->history_list))
        return;
    GtkWidget *none = gtk_label_new("Nothing downloaded yet.");
    gtk_widget_add_css_class(none, "dim-label");
    gtk_widget_add_css_class(none, "bb-web-row");
    gtk_box_append(GTK_BOX(w->history_list), none);
}

/* ---- The loop ---- */

typedef struct {
    int64_t token;
} timer;

static gboolean on_timer(gpointer data)
{
    timer *t = data;
    emit(BBWEB_TIMER, 0, 0, NULL, NULL, NULL, t->token);
    g_free(t);
    return G_SOURCE_REMOVE;
}

void bbweb_after(int ms, int64_t token)
{
    timer *t = g_new(timer, 1);
    t->token = token;
    g_timeout_add_full(G_PRIORITY_DEFAULT, ms < 0 ? 0 : (guint)ms, on_timer, t, NULL);
    g_main_context_wakeup(NULL);
}

/* Downloads the last window stopped get a few seconds to say so (and be
 * kept in the history) before `bluebox web` ends. */
static gboolean on_run_tick(gpointer data) { return G_SOURCE_CONTINUE; }

void bbweb_run(void)
{
    web.done = false;
    gint64 deadline = 0;
    guint tick = g_timeout_add(250, on_run_tick, NULL);
    for (;;) {
        if (web.done)
            break;
        if (bbweb_window_count() > 0 || bbbrowser_window_count() > 0) {
            deadline = 0;
        } else {
            if (!web.downloads || g_hash_table_size(web.downloads) == 0)
                break;
            if (!deadline)
                deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
            if (g_get_monotonic_time() > deadline)
                break;
        }
        g_main_context_iteration(NULL, true);
    }
    g_source_remove(tick);
    while (g_main_context_pending(NULL))
        g_main_context_iteration(NULL, false);
}

void bbweb_quit(void)
{
    web.done = true;
    g_main_context_wakeup(NULL);
}

bool bbweb_snap(int win, const char *path)
{
    webwin *w = win_of(win);
    if (!w)
        return false;
    GtkWidget *g = w->auth ? w->auth : w->win; /* a sign-in prompt up: it */
    int width = gtk_widget_get_width(g), height = gtk_widget_get_height(g);
    if (width <= 0 || height <= 0)
        return false;
    GdkPaintable *paintable = gtk_widget_paintable_new(g);
    GtkSnapshot *snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(paintable, snapshot, width, height);
    GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
    GskRenderer *renderer = gtk_native_get_renderer(GTK_NATIVE(g));
    bool ok = false;
    if (node && renderer) {
        GdkTexture *t = gsk_renderer_render_texture(renderer, node, NULL);
        ok = gdk_texture_save_to_png(t, path);
        g_object_unref(t);
    }
    if (node)
        gsk_render_node_unref(node);
    g_object_unref(paintable);
    return ok;
}

bool bbweb_init(const char *app_id, bbweb_handler handler, const char *data_dir, const char *cache_dir,
                const char *bookmarks)
{
    if (web.ready) {
        web.handler = handler;
        return true;
    }
    if (app_id && *app_id && !g_get_prgname())
        g_set_prgname(app_id);
    if (!gtk_init_check())
        return false;
    if (!g_get_application_name())
        g_set_application_name("Get Software");
    web.handler = handler;
    web.windows = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    web.downloads = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, dl_free);
    web.bookmarks = g_strdup(bookmarks);
    web.data_dir = g_strdup(data_dir);
    web.issuers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_bytes_unref);
    web.allowed = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    web.credentials = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    g_mkdir_with_parents(data_dir, 0700);
    g_mkdir_with_parents(cache_dir, 0700);
    web.session = webkit_network_session_new(data_dir, cache_dir);
    /* The cookies kept from run to run, in Blue Box's folder. */
    char *cookies = g_build_filename(data_dir, "cookies.sqlite", NULL);
    webkit_cookie_manager_set_persistent_storage(webkit_network_session_get_cookie_manager(web.session), cookies,
                                                 WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
    g_free(cookies);
    /* Passwords the person asks to remember: WebKit's to keep, in the
     * desktop's Secret Service. */
    webkit_network_session_set_persistent_credential_storage_enabled(web.session, true);
    g_signal_connect(web.session, "download-started", G_CALLBACK(on_download_started), NULL);
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, ".bb-web-row { padding: 6px 10px; }"
                                           ".bb-web-status { padding: 2px 10px 4px; font-size: smaller; }"
                                           ".bb-web-prompt { padding: 14px; }"
                                           ".bb-web-history { border-left: 1px solid alpha(currentColor, 0.15); }"
                                           ".bb-web-history-head { padding: 6px 10px; }");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    web.ready = true;
    return true;
}

#else

#include "gtkweb.h"

bool bbweb_init(const char *app_id, bbweb_handler handler, const char *data_dir, const char *cache_dir,
                const char *bookmarks)
{
    (void)app_id, (void)handler, (void)data_dir, (void)cache_dir, (void)bookmarks;
    return false;
}

#endif
