/* llm.h - streaming model calls on the event loop (spec/protocol.md 6-7).
 * Implemented in src/llm.c (+ src/http.c, src/tls.c, src/sse.c, src/auth.c).
 *
 * One call = one HTTPS request; events arrive through callbacks on the loop
 * thread in stream order: any number of on_delta / on_tool, then exactly one
 * on_finish. Tool calls are reported only once complete and parsed as a JSON
 * object (fragments never escape). Adapters never retry after the response
 * started streaming (spec section 6).
 */
#ifndef STING_LLM_H
#define STING_LLM_H

#include "sting/loop.h"
#include "sting/types.h"

typedef struct st_llm_call st_llm_call;

typedef struct {
	void *ud;
	/* channel is "text" or "thinking"; text is valid only during the call. */
	void (*on_delta)(void *ud, const char *channel, const char *text, size_t n);
	/* Complete, JSON-validated tool call (args = compact JSON object). */
	void (*on_tool)(void *ud, const st_tool_call *call);
	/* Exactly once. On success err == NULL, done holds model/stop/usage and
	 * assistant is the full assistant message (text, thinking + signatures,
	 * tool calls) to append to the conversation; both live in arena until
	 * the callback returns. On failure err is set and the rest may be NULL. */
	void (*on_finish)(void *ud, const st_done *done, const st_message *assistant,
			  const st_error *err);
} st_llm_handler;

/* Start a call. Credentials come from src/auth.c for the provider named by
 * req->model ("anthropic/..." or "openai/..."). Returns NULL with st_err
 * when the request cannot be started at all (no credentials, bad model). */
st_llm_call *st_llm_stream(st_loop *loop, const st_model_request *req, const st_llm_handler *h);
/* Abort an in-flight call; on_finish is still delivered (err code
 * "cancelled"). Safe to call from inside callbacks. */
void st_llm_cancel(st_llm_call *call);

#endif
