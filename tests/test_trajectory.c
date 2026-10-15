#include "sting/trajectory.h"
#include "sting/json.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define S(x) ((st_str){(char *)(x),sizeof(x)-1})
static st_envelope event(st_kind k) { st_envelope e={0}; e.kind=k; e.from.actor=S("ask"); return e; }
static st_json *load(const char *dir,st_arena *a,st_buf *b) {
 char path[512]; snprintf(path,sizeof path,"%s/trajectory.json",dir); int fd=open(path,O_RDONLY); assert(fd>=0); struct stat s; assert(fstat(fd,&s)==0); assert((s.st_mode&0777)==0600); char buf[4096]; ssize_t n; while((n=read(fd,buf,sizeof buf))>0) st_buf_put(b,buf,(size_t)n); assert(n==0); close(fd); st_json *v=st_json_parse(a,b->p,b->n); assert(v); return v;
}
static void clean(const char *dir) { char p[512]; snprintf(p,sizeof p,"%s/trajectory.json",dir); unlink(p); snprintf(p,sizeof p,"%s/.trajectory.tmp",dir); unlink(p); assert(rmdir(dir)==0); }
int main(void) {
 char dir[]="/tmp/sting-trajectory-XXXXXX"; assert(mkdtemp(dir));
 st_trajectory *t=st_trajectory_open(dir,"test/model",S("task\nfull")); assert(t);
 st_envelope e=event(ST_KIND_DELTA); e.body.delta=(st_delta){S("thinking"),S("reason")}; assert(st_trajectory_event(t,&e)==0);
 e=event(ST_KIND_DONE); e.body.done=(st_done){.model=S("test/model"),.stop=S("tool_use"),.usage={11,12,13,14},.upstream_attempts={3,2,1,1},.has_upstream_attempts=true}; assert(st_trajectory_event(t,&e)==0);
 e=event(ST_KIND_TOOL_CALL); e.body.tool_call=(st_tool_call){S("one"),S("bash"),S("{\"cmd\":\"printf \\\"full\\\"\",\"nested\":[1,true]}")}; assert(st_trajectory_event(t,&e)==0);
 e=event(ST_KIND_TOOL_RESULT); e.body.tool_result=(st_tool_result){S("one"),S("bash"),S("error"),S("full\nresult\000tail"),true}; assert(st_trajectory_event(t,&e)==0);
 e.body.tool_result=(st_tool_result){S("missing"),S("bash"),S("denied"),S("not executed"),false}; assert(st_trajectory_event(t,&e)==0);
 e=event(ST_KIND_DELTA); e.body.delta=(st_delta){S("text"),S("next partial")}; assert(st_trajectory_event(t,&e)==0);
 /* A new delta flushes the completed inference, not its post-Done tool call. */
 e=event(ST_KIND_TOOL_CALL); e.body.tool_call=(st_tool_call){S("bad"),S("bash"),S("[not-json")}; assert(st_trajectory_event(t,&e)==0);
 e=event(ST_KIND_TOKEN_RATE); e.body.token_rate.total_in=90; e.body.token_rate.total_out=80; assert(st_trajectory_event(t,&e)==0);
 st_trajectory_cancel(t); assert(st_trajectory_finish(t,"cancelled","signal",true)<0); st_trajectory_free(t);
 st_arena *a=st_arena_new(4096); st_buf b={0}; st_json *root=load(dir,a,&b); assert(!strcmp(st_json_get_str(root,"schema_version"),"ATIF-v1.7"));
 st_json *steps=st_json_get(root,"steps"); assert(steps->n==3); st_json *turn=steps->child->next; assert(!strcmp(st_json_get_str(turn,"reasoning_content"),"reason")); assert(st_json_get(turn,"tool_calls")->n==1);
 st_json *res=st_json_get(st_json_get(turn,"observation"),"results"); assert(res->n==2); assert(!strcmp(st_json_get_str(res->child,"source_call_id"),"one")); assert(st_json_get(res->child,"content")->n==16); assert(!st_json_get(res->child->next,"source_call_id"));
 int64_t n; assert(st_json_get_int(st_json_get(turn,"metrics"),"prompt_tokens",&n)==0&&n==38); assert(!st_json_get(turn->next,"tool_calls"));
 assert(st_json_true(st_json_get(st_json_get(turn->next,"extra"),"partial")));
 st_json *summary=st_json_get(st_json_get(turn,"extra"),"upstream_attempts"); assert(summary); assert(st_json_get_int(summary,"generation",&n)==0&&n==3); assert(st_json_get_int(summary,"transport",&n)==0&&n==2); assert(st_json_get_int(summary,"control",&n)==0&&n==1); assert(st_json_get_int(summary,"failed",&n)==0&&n==1);
 assert(!st_json_get(st_json_get(turn->next,"extra"),"upstream_attempts"));
 st_json *extra=st_json_get(root,"extra"); assert(st_json_true(st_json_get(extra,"cancellation_requested"))); assert(!strcmp(st_json_get_str(extra,"final_state"),"cancelled")); assert(strstr(b.p,"[not-json")); assert(!st_json_get(st_json_get(root,"final_metrics"),"total_cost_usd"));
 st_buf_free(&b); st_arena_free(a); clean(dir);
 char success[]="/tmp/sting-trajectory-success-XXXXXX"; assert(mkdtemp(success)); t=st_trajectory_open(success,"test",S("task")); assert(t);
 e=event(ST_KIND_DELTA); e.body.delta=(st_delta){S("text"),S("partial answer")}; assert(st_trajectory_event(t,&e)==0);
 e=event(ST_KIND_ERROR); e.body.error=(st_error){.code=S("http"),.message=S("HTTP 400: intentional provider failure"),.upstream_attempts={2,1,1,2},.has_upstream_attempts=true}; assert(st_trajectory_event(t,&e)==0);
 assert(st_trajectory_finish(t,"failed","provider error",true)==0); st_trajectory_free(t);
 a=st_arena_new(4096); root=load(success,a,&b); steps=st_json_get(root,"steps"); assert(steps->n==3); turn=steps->child->next; assert(!strcmp(st_json_get_str(turn,"message"),"partial answer")); assert(!st_json_get(turn,"metrics")); assert(st_json_true(st_json_get(st_json_get(turn,"extra"),"partial")));
 st_json *error_step=turn->next; assert(!strcmp(st_json_get_str(error_step,"source"),"system")); assert(!strcmp(st_json_get_str(error_step,"message"),"error http: HTTP 400: intentional provider failure"));
 st_json *error=st_json_get(st_json_get(error_step,"extra"),"error"); assert(!strcmp(st_json_get_str(error,"code"),"http")); assert(!strcmp(st_json_get_str(error,"message"),"HTTP 400: intentional provider failure")); assert(!st_json_true(st_json_get(error,"retryable")));
 summary=st_json_get(error,"upstream_attempts"); assert(summary); assert(st_json_get_int(summary,"generation",&n)==0&&n==2); assert(st_json_get_int(summary,"transport",&n)==0&&n==1); assert(st_json_get_int(summary,"control",&n)==0&&n==1); assert(st_json_get_int(summary,"failed",&n)==0&&n==2);
 assert(!st_json_get(st_json_get(root,"final_metrics"),"total_prompt_tokens")); assert(st_json_true(st_json_get(st_json_get(root,"extra"),"incomplete"))); st_buf_free(&b); st_arena_free(a); clean(success);
 char unsafe[]="/tmp/sting-trajectory-mode-XXXXXX"; assert(mkdtemp(unsafe)); assert(chmod(unsafe,0755)==0); assert(!st_trajectory_open(unsafe,"test",S("task"))); assert(rmdir(unsafe)==0);
 char fail[]="/tmp/sting-trajectory-fail-XXXXXX"; assert(mkdtemp(fail)); t=st_trajectory_open(fail,"test",S("task")); assert(t); char path[512]; snprintf(path,sizeof path,"%s/.trajectory.tmp",fail); int fd=open(path,O_CREAT|O_EXCL|O_WRONLY,0600); assert(fd>=0); close(fd); assert(st_trajectory_finish(t,"failed","error",true)<0); st_trajectory_free(t); clean(fail);
 char linkpath[]="/tmp/sting-trajectory-link-XXXXXX"; assert(mkdtemp(linkpath)); assert(rmdir(linkpath)==0); assert(symlink("/tmp",linkpath)==0); assert(!st_trajectory_open(linkpath,"test",S("task"))); assert(unlink(linkpath)==0);
 return 0;
}
