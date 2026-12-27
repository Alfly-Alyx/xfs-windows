#pragma once
/* xfsprogs n'utilise de liburcu que l'initialisation et les atomiques */
#define rcu_init()			do { } while (0)
#define rcu_register_thread()		do { } while (0)
#define rcu_unregister_thread()		do { } while (0)
#define cmm_smp_mb()			__atomic_thread_fence(__ATOMIC_SEQ_CST)
