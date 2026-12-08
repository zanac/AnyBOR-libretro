/*
 * ANY_EXT - native script extensions of the AnyBOR 8023 engine.
 * Script profiler hooks, called by the interpreter around every CALL.
 *
 * Compiled only with -DANY_EXT (engine 8023); without it the hooks vanish.
 */
#ifndef ANY_PROF_H
#define ANY_PROF_H

#ifdef ANY_EXT
extern int any_prof_on;
struct Interpreter;
struct Instruction;
void any_prof_enter_call(void *interpreter, void *call);
void any_prof_leave(void);
/* the script call stack, at a runtime error (profiler on) */
void any_prof_print_stack(void);
/* call: the CALL instruction (script target or native function) */
#define ANY_PROF_ENTER(interp, call) do { if(any_prof_on) any_prof_enter_call(interp, call); } while(0)
#define ANY_PROF_LEAVE()     do { if(any_prof_on) any_prof_leave(); } while(0)
#define ANY_PROF_STACK_PRINT() any_prof_print_stack()
#else
#define ANY_PROF_ENTER(interp, call) do { } while(0)
#define ANY_PROF_LEAVE()     do { } while(0)
#define ANY_PROF_STACK_PRINT() do { } while(0)
#endif

#endif
