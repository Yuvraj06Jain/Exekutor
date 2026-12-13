#include "common/net.h"
#include "common/protocol.h"
#include "worker/heartbeat.h"
#include "worker/job.h"
#include "worker/telemetry.h"

int heartbeat_send(int sock, uint32_t worker_id){
    static struct{
        HeartbeatMsg hb;
        JobTelemetry jobs[MAX_JOBS];
    }msg;

    int n = jobs_fill_telemetry(msg.jobs, MAX_JOBS);
    msg.hb.worker_id = worker_id;
    msg.hb.cpu_load_pct = cpu_load_pct();
    msg.hb.running_jobs = jobs_running();

    return send_msg(sock, MSG_HEARTBEAT, &msg, (uint32_t)(sizeof(HeartbeatMsg) + (size_t)n * sizeof(JobTelemetry)));
}
