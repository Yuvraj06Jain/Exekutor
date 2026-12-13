#ifndef SCHEDULER_HEALTH_H
#define SCHEDULER_HEALTH_H

// Counts missed heartbeats, moves workers ALIVE -> SUSPECTED -> DEAD and rescues jobs of dead workers; call without cluster_lock held
void health_check(void);

#endif
