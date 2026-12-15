/* Bounded, nonblocking native task/thread read access for BSD diagnostics. */
#include <kern/task.h>
#include <kern/thread.h>
#include <mach/kern_return.h>
kern_return_t sony_m2_thread_ids(task_t task,uint64_t *ids,unsigned capacity,unsigned *thread_total){
 if(task==TASK_NULL||ids==NULL||thread_total==NULL||capacity>128)return KERN_INVALID_ARGUMENT;
 *thread_total=0;
 if(!task_lock_try(task))return KERN_ABORTED;
 thread_t thread;unsigned count=0;
 queue_iterate(&task->threads,thread,thread_t,task_threads){
  if(count<capacity)ids[count]=thread_tid(thread);
  ++count;
 }
 task_unlock(task);*thread_total=count;
 return KERN_SUCCESS;
}
