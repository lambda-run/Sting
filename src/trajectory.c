/* ATIF v1.7: harbor-framework/harbor rfcs/0001-trajectory-format.md. */
#include "sting/trajectory.h"
#include "sting/json.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct st_trajectory {
 int dir; char id[ST_ID_LEN+1]; char *model;
 st_buf steps, events, text, reasoning, calls, results, ids;
 size_t count; bool turn, done, failed, invalid_arguments, have_rate, cancellation_requested; st_usage usage, totals; st_token_rate rate;
 st_upstream_attempts upstream_attempts; bool has_upstream_attempts;
};
static void str(st_jw *w, const char *key, st_str s) { st_jw_key(w,key); st_jw_str(w,s.p,s.n); }
static void num(st_jw *w,const char *key,int64_t n) { st_jw_key(w,key); st_jw_int(w,n); }
static void attempts(st_jw *w,const st_upstream_attempts *a) {
 st_jw_key(w,"upstream_attempts"); st_jw_obj(w);
 num(w,"generation",a->generation); num(w,"transport",a->transport);
 num(w,"control",a->control); num(w,"failed",a->failed); st_jw_end_obj(w);
}
static void append(st_buf *b, const st_buf *v) { if(b->n) st_buf_putc(b,','); st_buf_put(b,v->p,v->n); }
static void reset(st_buf *b) { b->n=0; }
static void flush(st_trajectory *t) {
 if(!t->turn) return;
 st_buf b={0}; st_jw w; st_jw_init(&w,&b); st_jw_obj(&w);
 num(&w,"step_id",++t->count); st_jw_key(&w,"source"); st_jw_cstr(&w,"agent");
 str(&w,"message",(st_str){t->text.p,t->text.n});
 if(t->reasoning.n) str(&w,"reasoning_content",(st_str){t->reasoning.p,t->reasoning.n});
 if(t->calls.n) { st_jw_key(&w,"tool_calls"); st_buf_putc(&b,'['); st_buf_put(&b,t->calls.p,t->calls.n); st_buf_putc(&b,']'); }
 if(t->results.n) { st_jw_key(&w,"observation"); st_jw_obj(&w); st_jw_key(&w,"results"); st_buf_putc(&b,'['); st_buf_put(&b,t->results.p,t->results.n); st_buf_putc(&b,']'); st_jw_end_obj(&w); }
 if(t->done) { st_jw_key(&w,"metrics"); st_jw_obj(&w); num(&w,"prompt_tokens",t->usage.input_tokens+t->usage.cache_read_tokens+t->usage.cache_write_tokens); num(&w,"completion_tokens",t->usage.output_tokens); num(&w,"cached_tokens",t->usage.cache_read_tokens); st_jw_key(&w,"extra"); st_jw_obj(&w); num(&w,"cache_write_tokens",t->usage.cache_write_tokens); st_jw_end_obj(&w); st_jw_end_obj(&w); num(&w,"llm_call_count",1); }
 st_jw_key(&w,"extra"); st_jw_obj(&w); st_jw_key(&w,"inference_complete"); st_jw_bool(&w,t->done); st_jw_key(&w,"partial"); st_jw_bool(&w,!t->done); if(t->has_upstream_attempts) attempts(&w,&t->upstream_attempts); st_jw_end_obj(&w);
 st_jw_end_obj(&w); append(&t->steps,&b); st_buf_free(&b);
 reset(&t->text); reset(&t->reasoning); reset(&t->calls); reset(&t->results); reset(&t->ids); t->turn=t->done=false;
 t->has_upstream_attempts=false;
}
static int save(st_trajectory *t,const char *state,const char *detail,bool incomplete) {
 st_buf b={0}; st_jw w; st_jw_init(&w,&b); st_jw_obj(&w);
 st_jw_key(&w,"schema_version"); st_jw_cstr(&w,"ATIF-v1.7"); st_jw_key(&w,"session_id"); st_jw_cstr(&w,t->id);
 st_jw_key(&w,"agent"); st_jw_obj(&w); st_jw_key(&w,"name"); st_jw_cstr(&w,"sting-c"); st_jw_key(&w,"version"); st_jw_cstr(&w,STING_VERSION); st_jw_key(&w,"model_name"); st_jw_cstr(&w,t->model); st_jw_end_obj(&w);
 st_jw_key(&w,"steps"); st_buf_putc(&b,'['); st_buf_put(&b,t->steps.p,t->steps.n); st_buf_putc(&b,']');
 st_jw_key(&w,"notes"); st_jw_cstr(&w,"CLI events omit system prompts, tool definitions, judge/verifier prompts and internal calls, and partial streamed tool arguments. Raw events preserve all available data. Final meter totals include agent, judge and verifier; step metrics cover observed agent done events only. Costs and token IDs unavailable; absent, not zero. Interrupted calls may lack usage. Tool output may already be truncated by source, marked in extra.");
 st_jw_key(&w,"final_metrics"); st_jw_obj(&w); num(&w,"total_steps",t->count); if(t->have_rate) { num(&w,"total_prompt_tokens",t->rate.total_in); num(&w,"total_completion_tokens",t->rate.total_out); } st_jw_key(&w,"extra"); st_jw_obj(&w); st_jw_key(&w,"aggregate_meter_available"); st_jw_bool(&w,t->have_rate); num(&w,"completed_agent_prompt_tokens",t->totals.input_tokens+t->totals.cache_read_tokens+t->totals.cache_write_tokens); num(&w,"completed_agent_completion_tokens",t->totals.output_tokens); num(&w,"completed_agent_cache_read_tokens",t->totals.cache_read_tokens); num(&w,"completed_agent_cache_write_tokens",t->totals.cache_write_tokens); st_jw_end_obj(&w); st_jw_end_obj(&w);
 st_jw_key(&w,"extra"); st_jw_obj(&w);
 st_jw_key(&w,"upstream_attempts_scope"); st_jw_cstr(&w,"observed_done_and_error_events_only");
 st_jw_key(&w,"omissions"); st_jw_arr(&w);
 static const char *const omissions[] = {
  "system_prompt", "tool_definitions", "judge_verifier_conversations",
  "judge_verifier_tool_calls_and_results", "partial_provider_tool_arguments",
  "aggregate_cache_counts", "cost_usd", "token_ids", "judge_verifier_upstream_attempts"
 };
 for(size_t i=0;i<sizeof omissions/sizeof omissions[0];i++) st_jw_cstr(&w,omissions[i]);
 st_jw_end_arr(&w);
 st_jw_key(&w,"final_state"); st_jw_cstr(&w,state); st_jw_key(&w,"final_detail"); st_jw_cstr(&w,detail?detail:""); st_jw_key(&w,"incomplete"); st_jw_bool(&w,incomplete); st_jw_key(&w,"cancellation_requested"); st_jw_bool(&w,t->cancellation_requested); st_jw_key(&w,"events"); st_buf_putc(&b,'['); st_buf_put(&b,t->events.p,t->events.n); st_buf_putc(&b,']'); st_jw_end_obj(&w); st_jw_end_obj(&w);
 int fd=openat(t->dir,".trajectory.tmp",O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600); int rc=-1;
 if(fd<0) goto out;
 size_t off=0; while(off<b.n) { ssize_t n=write(fd,b.p+off,b.n-off); if(n<0&&errno==EINTR) continue; if(n<=0) goto close_out; off+=(size_t)n; }
 if(fsync(fd)<0) goto close_out;
 if(close(fd)<0) { fd=-1; goto close_out; } fd=-1;
 if(renameat(t->dir,".trajectory.tmp",t->dir,"trajectory.json")<0 || fsync(t->dir)<0) goto close_out;
 rc=0;
close_out: { int e=errno; if(fd>=0) close(fd); unlinkat(t->dir,".trajectory.tmp",0); errno=e; }
out: if(rc<0) { t->failed=true; st_seterr("trajectory: %s",strerror(errno)); } st_buf_free(&b); return rc;
}
st_trajectory *st_trajectory_open(const char *dir,const char *model,st_str task) {
 if(mkdir(dir,0700)<0&&errno!=EEXIST) { st_seterr("trajectory mkdir: %s",strerror(errno)); return NULL; }
 int fd=open(dir,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC); struct stat s;
 if(fd<0) { st_seterr("trajectory open: %s",strerror(errno)); return NULL; }
 if(fstat(fd,&s)<0 || s.st_uid!=geteuid() || (s.st_mode&0777)!=0700) { close(fd); st_seterr("trajectory directory must be owned by current user with mode 0700"); return NULL; }
 st_trajectory *t=st_xcalloc(1,sizeof *t); t->dir=fd; t->model=st_xstrndup(model,strlen(model)); st_new_id(t->id);
 st_jw w; st_jw_init(&w,&t->steps); st_jw_obj(&w); num(&w,"step_id",++t->count); st_jw_key(&w,"source"); st_jw_cstr(&w,"user"); str(&w,"message",task); st_jw_end_obj(&w);
 if(save(t,"running","",true)<0) { st_trajectory_free(t); return NULL; } return t;
}
int st_trajectory_event(st_trajectory *t,const st_envelope *e) {
 if(!t||t->failed) return t?-1:0;
 st_buf raw={0};
 if(e->kind==ST_KIND_TOOL_CALL) {
  const st_tool_call *c=&e->body.tool_call; st_arena *a=st_arena_new(1024); st_json *v=st_json_parse(a,c->args.p,c->args.n);
  st_jw w; st_jw_init(&w,&raw); st_jw_obj(&w);
  str(&w,"id",e->id); str(&w,"op",e->op); str(&w,"cause",e->cause);
  str(&w,"principal",e->principal); num(&w,"time",e->time);
  st_jw_key(&w,"from"); st_jw_obj(&w); str(&w,"actor",e->from.actor);
  st_jw_key(&w,"inc"); st_json_put_uint(&raw,e->from.inc); st_jw_end_obj(&w);
  st_jw_key(&w,"to"); st_jw_obj(&w); str(&w,"actor",e->to.actor);
  st_jw_key(&w,"inc"); st_json_put_uint(&raw,e->to.inc); st_jw_end_obj(&w);
  st_jw_key(&w,"kind"); st_jw_cstr(&w,"llm.tool");
  str(&w,"call_id",c->call_id); str(&w,"name",c->name); str(&w,"original_arguments",c->args);
  st_jw_key(&w,"arguments_base64"); st_json_put_b64(&raw,(const uint8_t *)c->args.p,c->args.n);
  st_jw_key(&w,"arguments_valid_object"); st_jw_bool(&w,v&&v->type==ST_JSON_OBJECT);
  if(!v||v->type!=ST_JSON_OBJECT) {
   t->invalid_arguments=true; st_jw_key(&w,"serialization_error");
   st_jw_cstr(&w,v?"tool arguments are not an object":st_errmsg());
  }
  st_jw_end_obj(&w);
  if(v&&v->type==ST_JSON_OBJECT) { st_buf call={0}; st_jw_init(&w,&call); st_jw_obj(&w); str(&w,"tool_call_id",c->call_id); str(&w,"function_name",c->name); st_jw_key(&w,"arguments"); st_jw_raw(&w,c->args.p,c->args.n); st_jw_end_obj(&w); append(&t->calls,&call); st_buf_free(&call); st_buf_putc(&t->ids,'\n'); st_buf_put(&t->ids,c->call_id.p,c->call_id.n); st_buf_putc(&t->ids,'\n'); }
  st_arena_free(a); t->turn=true;
 } else if(st_envelope_encode(e,&raw)<0) { t->failed=true; st_buf_free(&raw); return -1; }
 append(&t->events,&raw); st_buf_free(&raw);
 switch(e->kind) {
 case ST_KIND_DELTA: if(t->done) flush(t); t->turn=true; { st_delta d=e->body.delta; st_buf *b=d.channel.n==8&&!memcmp(d.channel.p,"thinking",8)?&t->reasoning:&t->text; st_buf_put(b,d.text.p,d.text.n); } break;
 case ST_KIND_TOOL_RESULT: {
  const st_tool_result *r=&e->body.tool_result; st_buf b={0}; st_jw w; st_jw_init(&w,&b); st_jw_obj(&w);
  bool found=false; for(size_t i=0;i+r->call_id.n+1<t->ids.n;i++) if(t->ids.p[i]=='\n'&&!memcmp(t->ids.p+i+1,r->call_id.p,r->call_id.n)&&t->ids.p[i+1+r->call_id.n]=='\n') found=true;
  if(found) { str(&w,"source_call_id",r->call_id); }
  str(&w,"content",r->output); st_jw_key(&w,"extra"); st_jw_obj(&w); str(&w,"call_id",r->call_id); str(&w,"name",r->name); str(&w,"status",r->status); st_jw_key(&w,"truncated"); st_jw_bool(&w,r->truncated); st_jw_end_obj(&w); st_jw_end_obj(&w); append(&t->results,&b); st_buf_free(&b); t->turn=true; break;
 }
 case ST_KIND_DONE: if(t->done) flush(t); t->turn=true; t->done=true; t->usage=e->body.done.usage; t->has_upstream_attempts=e->body.done.has_upstream_attempts; t->upstream_attempts=e->body.done.upstream_attempts; t->totals.input_tokens+=t->usage.input_tokens; t->totals.output_tokens+=t->usage.output_tokens; t->totals.cache_read_tokens+=t->usage.cache_read_tokens; t->totals.cache_write_tokens+=t->usage.cache_write_tokens; break;
 case ST_KIND_TOKEN_RATE: t->rate=e->body.token_rate; t->have_rate=true; break;
 case ST_KIND_ERROR: {
  flush(t);
  const st_error *error=&e->body.error;
  st_buf b={0}, message={0}; st_jw w;
  st_buf_puts(&message,"error "); st_buf_put(&message,error->code.p,error->code.n);
  st_buf_puts(&message,": "); st_buf_put(&message,error->message.p,error->message.n);
  st_jw_init(&w,&b); st_jw_obj(&w); num(&w,"step_id",++t->count);
  st_jw_key(&w,"source"); st_jw_cstr(&w,"system");
  str(&w,"message",(st_str){message.p,message.n});
  st_jw_key(&w,"extra"); st_jw_obj(&w); st_jw_key(&w,"error"); st_jw_obj(&w);
  str(&w,"code",error->code); str(&w,"message",error->message);
  st_jw_key(&w,"retryable"); st_jw_bool(&w,error->retryable);
  if(error->has_upstream_attempts) attempts(&w,&error->upstream_attempts);
  st_jw_end_obj(&w); st_jw_end_obj(&w); st_jw_end_obj(&w);
  append(&t->steps,&b); st_buf_free(&b); st_buf_free(&message); break;
 }
 default: break;
 }
 return 0;
}
void st_trajectory_cancel(st_trajectory *t) { if(t) t->cancellation_requested=true; }
int st_trajectory_finish(st_trajectory *t,const char *state,const char *detail,bool incomplete) { if(!t) return 0; flush(t); if(save(t,state&&*state?state:"partial",detail,incomplete||t->failed)<0) return -1; if(t->failed) { st_seterr("trajectory: event serialization failed; partial trace saved"); return -1; } if(t->invalid_arguments) { st_seterr("trajectory: invalid tool arguments preserved in extra.events"); return -1; } return 0; }
void st_trajectory_free(st_trajectory *t) { if(!t)return; close(t->dir); free(t->model); st_buf_free(&t->steps); st_buf_free(&t->events); st_buf_free(&t->text); st_buf_free(&t->reasoning); st_buf_free(&t->calls); st_buf_free(&t->results); st_buf_free(&t->ids); free(t); }
