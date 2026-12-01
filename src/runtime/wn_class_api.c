/*
 * wn_class_api.c - public ABI for the blob v8 runtime class cascade.
 *
 * The app-level entry points forward to the view surface, which resolves the
 * opaque handle and calls the core cascade. Class ids are document-bound:
 * after wn_view_replace_document every id must be re-resolved against the new
 * CLASSES table (a numerically valid id from the old document cannot be
 * detected as stale).
 */
#include "webnative.h"
#include "wn_app.h"
#include "wn_core.h"
#include "wn_view.h"

#include "wn_internal.h"
#include "view_internal.h"
#include "document/wn_document_format.h"

wn_status wn_view_node_set_class(wn_view *view, wn_node_id node,
                                 uint32_t class_id, int enabled)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_class: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = wn_view_resolve_handle(view, node);
    if (index < 0) {
        wn_set_error("wn_node_set_class: dead node handle");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (class_id == 0u) {
        wn_set_error("wn_node_set_class: class id 0 does not exist");
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_set_class_id((wn_core *)wn_view_core(view), index,
                                  class_id, enabled != 0);
    if (result == -2) {
        wn_set_error("wn_node_set_class: out of memory for the base snapshot");
        return WN_ERR_OUT_OF_MEMORY;
    }
    if (result != 0) {
        wn_set_error("wn_node_set_class: class id %u is not in this document",
                     (unsigned)class_id);
        return WN_ERR_INVALID_ARGUMENT;
    }
    return WN_OK;
}

wn_status wn_view_node_set_class_name(wn_view *view, wn_node_id node,
                                      const char *name, int enabled)
{
    uint32_t class_id;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_set_class_name: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (name == NULL || name[0] == '\0') {
        wn_set_error("wn_node_set_class_name: class name is empty");
        return WN_ERR_INVALID_ARGUMENT;
    }
    class_id = wn_core_class_id((const wn_core *)wn_view_core(view), name);
    if (class_id == 0u) {
        wn_set_error("wn_node_set_class_name: unknown class '%s'", name);
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_node_set_class(view, node, class_id, enabled);
}

wn_status wn_view_node_clear_classes(wn_view *view, wn_node_id node)
{
    int index;
    int result;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_node_clear_classes: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    index = wn_view_resolve_handle(view, node);
    if (index < 0) {
        wn_set_error("wn_node_clear_classes: dead node handle");
        return WN_ERR_INVALID_ARGUMENT;
    }
    result = wn_core_clear_classes((wn_core *)wn_view_core(view), index);
    if (result == -2) {
        wn_set_error("wn_node_clear_classes: out of memory");
        return WN_ERR_OUT_OF_MEMORY;
    }
    if (result != 0) {
        wn_set_error("wn_node_clear_classes: cannot restore the node");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return WN_OK;
}

uint64_t wn_view_node_class_mask(wn_view *view, wn_node_id node, int word)
{
    int index;
    if (view == NULL || word < 0 || word >= WN_MAX_DOC_CLASS_WORDS) {
        return 0u;
    }
    index = wn_view_resolve_handle(view, node);
    if (index < 0) {
        return 0u;
    }
    return (uint64_t)wn_core_class_mask_word((const wn_core *)wn_view_core(view),
                                             index, word);
}

wn_status wn_node_set_class(wn_app *app, wn_node_id node, uint32_t class_id,
                            int enabled)
{
    wn_clear_error();
    if (app == NULL || wn_app_view(app) == NULL) {
        wn_set_error("wn_node_set_class: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_node_set_class(wn_app_view(app), node, class_id, enabled);
}

wn_status wn_node_set_class_name(wn_app *app, wn_node_id node,
                                 const char *name, int enabled)
{
    wn_clear_error();
    if (app == NULL || wn_app_view(app) == NULL) {
        wn_set_error("wn_node_set_class_name: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_node_set_class_name(wn_app_view(app), node, name, enabled);
}

wn_status wn_node_clear_classes(wn_app *app, wn_node_id node)
{
    wn_clear_error();
    if (app == NULL || wn_app_view(app) == NULL) {
        wn_set_error("wn_node_clear_classes: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_node_clear_classes(wn_app_view(app), node);
}

uint64_t wn_node_class_mask(wn_app *app, wn_node_id node, int word)
{
    if (app == NULL || wn_app_view(app) == NULL) {
        return 0u;
    }
    return wn_view_node_class_mask(wn_app_view(app), node, word);
}

/* ------------------------------------------------- blob v10 token overrides */

wn_status wn_view_set_token(wn_view *view, uint32_t token_id, const char *value)
{
    const wn_document *document;
    const char *name = NULL;
    int result;
    wn_clear_error();
    if (view == NULL || view->core == NULL) {
        wn_set_error("wn_app_set_token: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    document = wn_core_document(view->core);
    if (token_id == 0u || token_id > wn_document_token_count(document)) {
        wn_set_error("wn_app_set_token: token id %u is not in this document",
                     (unsigned)token_id);
        return WN_ERR_INVALID_ARGUMENT;
    }
    name = wn_document_token_name(document, token_id);
    result = wn_core_set_token(view->core, token_id, value);
    if (result == -3) {
        wn_set_error("wn_app_set_token: out of memory applying '%s'",
                     name != NULL ? name : "token");
        return WN_ERR_OUT_OF_MEMORY;
    }
    if (result == -2) {
        wn_set_error("wn_app_set_token: '%s' is referenced by a property that "
                     "cannot be re-resolved at runtime",
                     name != NULL ? name : "token");
        return WN_ERR_UNSUPPORTED;
    }
    if (result != 0) {
        wn_set_error("wn_app_set_token: '%s' does not accept '%.96s'",
                     name != NULL ? name : "token", value != NULL ? value : "");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (wn_core_needs_layout(view->core)) {
        view_mark_geometry(view);
    }
    return WN_OK;
}

wn_status wn_app_set_token(wn_app *app, uint32_t token_id, const char *value)
{
    wn_clear_error();
    if (app == NULL || wn_app_view(app) == NULL) {
        wn_set_error("wn_app_set_token: app is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    return wn_view_set_token(wn_app_view(app), token_id, value);
}
