/* PetFeed: prototipo de banco. Basado en la infraestructura CoAPS del Lab 8.
 * No usar con una mascota sin validar mecánica, precisión y fallos de energía.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/irq.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/random/random.h>
#include <zephyr/sys/util.h>
#include <zcbor_encode.h>
#include <zcbor_decode.h>
#include "app.h"
LOG_MODULE_REGISTER(petfeed, LOG_LEVEL_INF);

/* Ajustar SOLO después de probar el servo sin compuerta ni alimento. */
#define CLOSED_US 1000
#define OPEN_US 1500
#define MAX_OPEN_MS 5000
#define TEST_OPEN_MS 500
/* NutriPaw: PUT /act/dispense abre y S cierra solo a los DISPENSE_MS. */
#define DISPENSE_MS 3000

static const struct device *const pwm = DEVICE_DT_GET(DT_NODELABEL(ledc0));
static K_MUTEX_DEFINE(mu);
enum phase { IDLE, DISPENSING, SETTLING, SUCCESS, FAULT, DRY_TEST, REMOTE };
static enum phase state = IDLE;
static bool hw_ok, close_fault, armed, auto_enabled;
static bool valve_open; /* último comando PWM aceptado */
static int64_t next_allowed;
static int64_t deadline, arm_deadline;
static uint32_t active_id;
static int fault;
const char *reading_sensor_name(void) { return "remote sensors on C"; }

static int servo_set(bool open)
{
    if (!device_is_ready(pwm)) return -ENODEV;
    int r=pwm_set(pwm,0,PWM_USEC(20000),PWM_USEC(open?OPEN_US:CLOSED_US),0);
    if (!r) { valve_open=open; led_show_valve(open); }
    return r;
}
static void fail(int why)
{
    armed=false; auto_enabled=false;
    close_fault = servo_set(false) < 0;
    state=FAULT;
    fault=close_fault?4:why;
    LOG_ERR("PetFeed fault %d; close command %s", fault,close_fault?"failed":"sent");
}
static bool busy(void) { return state==DRY_TEST || state==DISPENSING || state==REMOTE; }
/* One locally armed, empty-mechanism test. Never claim grams delivered. */
static int accept(uint32_t id, unsigned g)
{
    if (!id || g<50 || g>150) return -EINVAL;
    if (id==active_id) return 1;
    if (!hw_ok || busy() || state==FAULT || !armed ||
        k_uptime_get()>=arm_deadline) return -EBUSY;
    armed=false;
    active_id=id;
    deadline=k_uptime_get()+TEST_OPEN_MS;
    if (servo_set(true)<0) { fail(4); return -EIO; }
    state=DRY_TEST;
    LOG_INF("Remote dry test id=%u; no weight verified",id);
    return 0;
}
/* Separate automatic endpoint; only enabled for supervised commissioning. */
static int accept_auto(uint32_t id, unsigned g)
{
    if (!id || g != 100) return -EINVAL;
    if (id == active_id) return -EALREADY;
    if (!hw_ok || !auto_enabled || armed || busy() || state == FAULT ||
        k_uptime_get() < next_allowed) return -EBUSY;
    active_id=id;
    deadline=k_uptime_get()+MAX_OPEN_MS;
    if (servo_set(true)<0) { fail(4); return -EIO; }
    state=DISPENSING;
    LOG_INF("AUTO start id=%u; target=%u g",id,g);
    return 0;
}
static void sampler(void *a, void *b, void *c)
{
    ARG_UNUSED(a); ARG_UNUSED(b); ARG_UNUSED(c);
    k_mutex_lock(&mu,K_FOREVER);
    hw_ok=servo_set(false)==0;
    if (!hw_ok) fail(4);
    k_mutex_unlock(&mu);
    while (true) {
        watchdog_feed_sampler();
        k_mutex_lock(&mu,K_FOREVER);
        int64_t now=k_uptime_get();
        if (armed && now>=arm_deadline) armed=false;
        if (busy() && now>=deadline) {
            if (state==DISPENSING) fail(6);
            else if (servo_set(false)<0) fail(4);
            else {LOG_INF("%s ended; close command sent", state==REMOTE?"Dispense":"Dry test"); state=IDLE;}
        } else if (state==FAULT && close_fault) {
            close_fault=servo_set(false)<0;
        }
        k_mutex_unlock(&mu);
        k_sleep(K_MSEC(20));
    }
}
K_THREAD_DEFINE(petfeed_tid,4096,sampler,NULL,NULL,NULL,10,0,100);

/* All values are read under the mutex. Never report invalid weights as current. */
static int reply(struct coap_resource *res, struct coap_packet *req,
                 struct net_sockaddr *addr, net_socklen_t addr_len, uint8_t code)
{
    uint8_t cb[96], buf[CONFIG_COAP_SERVER_MESSAGE_SIZE];
    struct coap_packet rsp;
    ZCBOR_STATE_E(zs, 1, cb, sizeof(cb), 1);
    k_mutex_lock(&mu,K_FOREVER);
    bool vs=false, vb=false;
    bool encoded=zcbor_map_start_encode(zs,9) &&
        zcbor_tstr_put_lit(zs,"s") && zcbor_int32_put(zs,0) &&
        zcbor_tstr_put_lit(zs,"b") && zcbor_int32_put(zs,0) &&
        zcbor_tstr_put_lit(zs,"vs") && zcbor_uint32_put(zs,vs) &&
        zcbor_tstr_put_lit(zs,"vb") && zcbor_uint32_put(zs,vb) &&
        zcbor_tstr_put_lit(zs,"state") && zcbor_uint32_put(zs,state) &&
        zcbor_tstr_put_lit(zs,"id") && zcbor_uint32_put(zs,active_id) &&
        zcbor_tstr_put_lit(zs,"g") && zcbor_int32_put(zs,0) &&
        zcbor_tstr_put_lit(zs,"fault") && zcbor_uint32_put(zs,fault) &&
        zcbor_tstr_put_lit(zs,"ready") && zcbor_uint32_put(zs,hw_ok && armed && k_uptime_get()<arm_deadline && !busy() && state!=FAULT) &&
        zcbor_map_end_encode(zs,9);
    k_mutex_unlock(&mu);
    if (!encoded) return -ENOMEM;
    int r=response_init(&rsp,buf,sizeof(buf),req,code);
    if (!r) r=coap_append_option_int(&rsp,COAP_OPTION_CONTENT_FORMAT,COAP_CONTENT_FORMAT_APP_CBOR);
    if (!r) r=coap_append_option_int(&rsp,COAP_OPTION_MAX_AGE,0);
    if (!r) r=coap_packet_append_payload_marker(&rsp);
    if (!r) r=coap_packet_append_payload(&rsp,cb,zs->payload-cb);
    return r<0?r:coap_resource_send(res,&rsp,addr,addr_len,NULL);
}
static int status_get(struct coap_resource *res, struct coap_packet *req, struct net_sockaddr *addr,net_socklen_t len)
{
    int r=rate_limit_check(res,req,addr,len);
    if(r) return r<0?r:0;
    return reply(res,req,addr,len,COAP_RESPONSE_CODE_CONTENT);
}
static int request_post(bool automatic, struct coap_resource *res, struct coap_packet *req, struct net_sockaddr *addr,net_socklen_t len)
{
    int r=rate_limit_check(res,req,addr,len);
    if(r) return r<0?r:0;
    uint16_t n;
    const uint8_t *p=coap_packet_get_payload(req,&n);
    if (!p || !n || coap_get_option_int(req,COAP_OPTION_CONTENT_FORMAT)!=COAP_CONTENT_FORMAT_APP_CBOR) return COAP_RESPONSE_CODE_BAD_REQUEST;
    ZCBOR_STATE_D(zs, 1, p, n, 1, 0);
    uint32_t id,g;
    if (!(zcbor_map_start_decode(zs) && zcbor_tstr_expect_lit(zs,"id") && zcbor_uint32_decode(zs,&id) &&
          zcbor_tstr_expect_lit(zs,"g") && zcbor_uint32_decode(zs,&g) && zcbor_map_end_decode(zs)) || zs->payload != p+n) return COAP_RESPONSE_CODE_BAD_REQUEST;
    k_mutex_lock(&mu,K_FOREVER);
    r=automatic?accept_auto(id,g):accept(id,g);
    k_mutex_unlock(&mu);
    /* A duplicate is never actuated; the caller can query the current status. */
    return reply(res,req,addr,len,r>=0?COAP_RESPONSE_CODE_CHANGED:COAP_RESPONSE_CODE_BAD_REQUEST);
}
static int feed_post(struct coap_resource *res, struct coap_packet *req, struct net_sockaddr *addr,net_socklen_t len)
{ return request_post(false,res,req,addr,len); }
static int auto_post(struct coap_resource *res, struct coap_packet *req, struct net_sockaddr *addr,net_socklen_t len)
{ return request_post(true,res,req,addr,len); }
/* NutriPaw: respuesta {"open": <bool>} en CBOR */
static int open_reply(struct coap_resource *res, struct coap_packet *req,
                      struct net_sockaddr *addr, net_socklen_t addr_len, uint8_t code)
{
    uint8_t cb[16], buf[64];
    struct coap_packet rsp;
    ZCBOR_STATE_E(zs, 1, cb, sizeof(cb), 1);
    k_mutex_lock(&mu,K_FOREVER);
    bool open=valve_open;
    k_mutex_unlock(&mu);
    if (!(zcbor_map_start_encode(zs,1) && zcbor_tstr_put_lit(zs,"open") &&
          zcbor_bool_put(zs,open) && zcbor_map_end_encode(zs,1))) return -ENOMEM;
    int r=response_init(&rsp,buf,sizeof(buf),req,code);
    if (!r) r=coap_append_option_int(&rsp,COAP_OPTION_CONTENT_FORMAT,COAP_CONTENT_FORMAT_APP_CBOR);
    if (!r) r=coap_append_option_int(&rsp,COAP_OPTION_MAX_AGE,0);
    if (!r) r=coap_packet_append_payload_marker(&rsp);
    if (!r) r=coap_packet_append_payload(&rsp,cb,zs->payload-cb);
    return r<0?r:coap_resource_send(res,&rsp,addr,addr_len,NULL);
}
static int stop_put(struct coap_resource *res, struct coap_packet *req, struct net_sockaddr *addr,net_socklen_t len)
{
    /* A stop must not be blocked by the normal telemetry rate limiter. */
    k_mutex_lock(&mu,K_FOREVER);
    armed=false; auto_enabled=false;
    if (state==REMOTE) {
        /* Parada del dashboard: cerrar sin dejar la placa en falla. */
        if (servo_set(false)<0) fail(4); else state=IDLE;
    } else if(busy()) fail(5); else if(servo_set(false)<0) fail(4);
    bool ok=!close_fault;
    k_mutex_unlock(&mu);
    LOG_INF("STOP remoto; close command %s", ok?"sent":"failed");
    return open_reply(res,req,addr,len,ok?COAP_RESPONSE_CODE_CHANGED:COAP_RESPONSE_CODE_INTERNAL_ERROR);
}
/* NutriPaw: PUT o POST /act/dispense. El cuerpo se ignora; S se cierra solo. */
static int dispense_put(struct coap_resource *res, struct coap_packet *req, struct net_sockaddr *addr,net_socklen_t len)
{
    int r=rate_limit_check(res,req,addr,len);
    if(r) return r<0?r:0;
    uint8_t code=COAP_RESPONSE_CODE_CHANGED;
    k_mutex_lock(&mu,K_FOREVER);
    if (state==REMOTE) {
        /* Ya está dispensando: repetir la orden no alarga la apertura. */
    } else if (!hw_ok || busy() || state==FAULT) {
        code=COAP_RESPONSE_CODE_SERVICE_UNAVAILABLE;
    } else if (servo_set(true)<0) {
        fail(4); code=COAP_RESPONSE_CODE_INTERNAL_ERROR;
    } else {
        state=REMOTE; deadline=k_uptime_get()+DISPENSE_MS;
        LOG_INF("DISPENSE remoto: abierto, cierre automatico en %d ms", DISPENSE_MS);
    }
    k_mutex_unlock(&mu);
    return open_reply(res,req,addr,len,code);
}
static int open_get(struct coap_resource *res, struct coap_packet *req, struct net_sockaddr *addr,net_socklen_t len)
{
    int r=rate_limit_check(res,req,addr,len);
    if(r) return r<0?r:0;
    return open_reply(res,req,addr,len,COAP_RESPONSE_CODE_CONTENT);
}
static int core_get(struct coap_resource *res, struct coap_packet *req, struct net_sockaddr *addr,net_socklen_t len)
{
    static const char links[]="</food/status>;ct=60,</status>;ct=60,"
                              "</act/dispense>;ct=60,</act/stop>;ct=60";
    uint8_t buf[192];
    struct coap_packet rsp;
    int r=response_init(&rsp,buf,sizeof(buf),req,COAP_RESPONSE_CODE_CONTENT);
    if (!r) r=coap_append_option_int(&rsp,COAP_OPTION_CONTENT_FORMAT,COAP_CONTENT_FORMAT_APP_LINK_FORMAT);
    if (!r) r=coap_packet_append_payload_marker(&rsp);
    if (!r) r=coap_packet_append_payload(&rsp,(const uint8_t *)links,sizeof(links)-1);
    return r<0?r:coap_resource_send(res,&rsp,addr,len,NULL);
}
static int finish_post(struct coap_resource *res, struct coap_packet *req, struct net_sockaddr *addr,net_socklen_t len)
{
    uint16_t n; const uint8_t *p=coap_packet_get_payload(req,&n);
    if(!p || !n || coap_get_option_int(req,COAP_OPTION_CONTENT_FORMAT)!=COAP_CONTENT_FORMAT_APP_CBOR) return COAP_RESPONSE_CODE_BAD_REQUEST;
    ZCBOR_STATE_D(zs,1,p,n,1,0); uint32_t id,g;
    if(!(zcbor_map_start_decode(zs)&&zcbor_tstr_expect_lit(zs,"id")&&zcbor_uint32_decode(zs,&id)&&zcbor_tstr_expect_lit(zs,"g")&&zcbor_uint32_decode(zs,&g)&&zcbor_map_end_decode(zs))||zs->payload!=p+n) return COAP_RESPONSE_CODE_BAD_REQUEST;
    k_mutex_lock(&mu,K_FOREVER);
    bool ok=false;
    if(id==active_id && id && state==DISPENSING && g==100) {
        if(servo_set(false)<0) fail(4);
        else {state=SUCCESS;next_allowed=k_uptime_get()+60000;ok=true;LOG_INF("AUTO close id=%u; PWM close commanded",id);}
    } else if(id==active_id && id && state==SUCCESS && g==100) ok=true;
    k_mutex_unlock(&mu);
    return reply(res,req,addr,len,ok?COAP_RESPONSE_CODE_CHANGED:COAP_RESPONSE_CODE_BAD_REQUEST);
}
static const char *const auto_path[]={"act","auto",NULL};
static const char *const finish_path[]={"act","finish",NULL};
COAP_RESOURCE_DEFINE(petfeed_auto, soilsense, {.post=auto_post,.path=auto_path});
COAP_RESOURCE_DEFINE(petfeed_finish, soilsense, {.post=finish_post,.path=finish_path});
static const char *const status_path[]={"food","status",NULL};
static const char *const status2_path[]={"status",NULL};
static const char *const dispense_path[]={"act","dispense",NULL};
static const char *const core_path[]={".well-known","core",NULL};
static const char *const feed_path[]={"act","feed",NULL};
static const char *const stop_path[]={"act","stop",NULL};
COAP_RESOURCE_DEFINE(petfeed_status, soilsense, {.get=open_get,.path=status_path});
COAP_RESOURCE_DEFINE(petfeed_status2, soilsense, {.get=open_get,.path=status2_path});
COAP_RESOURCE_DEFINE(petfeed_dispense, soilsense, {.put=dispense_put,.post=dispense_put,.path=dispense_path});
COAP_RESOURCE_DEFINE(petfeed_core, soilsense, {.get=core_get,.path=core_path});
COAP_RESOURCE_DEFINE(petfeed_feed, soilsense, {.get=status_get,.post=feed_post,.path=feed_path});
COAP_RESOURCE_DEFINE(petfeed_stop, soilsense, {.put=stop_put,.post=stop_put,.path=stop_path});

/* Local arming is temporary and only for a dry bench test. */
static int cmd_raw(const struct shell *sh,size_t argc,char **argv)
{
    ARG_UNUSED(argc); ARG_UNUSED(argv);
    k_mutex_lock(&mu,K_FOREVER);
    shell_print(sh,"state=%d open=%d hw=%d armed=%d id=%u fault=%d auto=%d",state,valve_open,hw_ok,armed,active_id,fault,auto_enabled);
    k_mutex_unlock(&mu); return 0;
}
static int cmd_arm(const struct shell *sh,size_t argc,char **argv)
{
    ARG_UNUSED(argc); ARG_UNUSED(argv);
    k_mutex_lock(&mu,K_FOREVER);
    if (!hw_ok || auto_enabled || busy() || state==FAULT) {k_mutex_unlock(&mu); return -EBUSY;}
    armed=true; arm_deadline=k_uptime_get()+30000;
    k_mutex_unlock(&mu);
    shell_print(sh,"One remote dry test armed for 30 s; no food or linkage"); return 0;
}
static int cmd_enable(const struct shell *sh,size_t argc,char **argv)
{
    ARG_UNUSED(argc);ARG_UNUSED(argv);
    k_mutex_lock(&mu,K_FOREVER);
    if(!hw_ok || busy() || state==FAULT || armed){k_mutex_unlock(&mu);return -EBUSY;}
    auto_enabled=true; k_mutex_unlock(&mu);
    shell_print(sh,"AUTO enabled for supervised bench; stop disables");return 0;
}
static int cmd_stop(const struct shell *sh,size_t argc,char **argv)
{
    ARG_UNUSED(sh); ARG_UNUSED(argc); ARG_UNUSED(argv);
    k_mutex_lock(&mu,K_FOREVER); armed=false; auto_enabled=false;
    if(busy()) fail(5); else if(servo_set(false)<0) fail(4);
    k_mutex_unlock(&mu); return 0;
}
static int cmd_reset(const struct shell *sh,size_t argc,char **argv)
{
    ARG_UNUSED(sh); ARG_UNUSED(argc); ARG_UNUSED(argv);
    k_mutex_lock(&mu,K_FOREVER); armed=false; auto_enabled=false;
    int r=-EBUSY;
    if(!busy() && servo_set(false)==0) {hw_ok=true; state=IDLE; fault=0; close_fault=false; r=0;}
    k_mutex_unlock(&mu); return r;
}
SHELL_STATIC_SUBCMD_SET_CREATE(petfeed_cmds,
 SHELL_CMD(raw,NULL,"Actuator status",cmd_raw),
 SHELL_CMD(arm,NULL,"Arm one remote dry test for 30 seconds",cmd_arm),
 SHELL_CMD(enable,NULL,"Enable supervised automatic mode",cmd_enable),
 SHELL_CMD(stop,NULL,"Disarm and close",cmd_stop),
 SHELL_CMD(reset,NULL,"Clear fault after physical inspection",cmd_reset),
 SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(petfeed,&petfeed_cmds,"PetFeed C supervised automation",NULL);
