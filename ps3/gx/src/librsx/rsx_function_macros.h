#ifdef RSX_FUNCTION_MACROS

#if RSX_UNSAFE
	#define RSX_FUNC(func)				rsx##func##Unsafe
#else
	#define RSX_FUNC(func)				rsx##func
#endif

#if RSX_INTERNAL

#if RSX_UNSAFE
	#define RSX_FUNC_INTERNAL(func)		__rsx##func##Unsafe
	#define RSX_CONTEXT_CURRENT_BEGIN(count) do {} while(0)	
#else
	/* The callback moves context->current to another block and is a function like any other. Without "memory" and the
	 * registers a call may change, the compiler kept using the old position: a command that did not fit was written half
	 * behind the old block and half into the new one. */
	s32 __attribute__((noinline,noipa)) rsxContextCallback(gcmContextData *context,u32 count)
	{
		register u64 ctx32 asm("3") = (u64)(u32)(u64)context;
		register u64 words asm("4") = count;
		register u64 opd asm("5") = (u64)(u32)(u64)context->callback;
		__asm__ __volatile__ (
			"stdu	1,-128(1)\n"
			"mr		31,2\n"
			"lwz	0,0(%2)\n"
			"lwz	2,4(%2)\n"
			"mtctr	0\n"
			"bctrl\n"
			"mr		2,31\n"
			"addi	1,1,128\n"
			: "+r"(ctx32), "+r"(words), "+b"(opd)
			:
			: "r0", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "r31", "lr", "ctr", "xer", "cr0", "cr1", "cr5", "cr6", "cr7",
			  "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8", "fr9", "fr10", "fr11", "fr12", "fr13", "memory"
		);
		return (s32)ctx32;
	}
	
	#define RSX_FUNC_INTERNAL(func)		__rsx##func
	#define RSX_CONTEXT_CURRENT_BEGIN(count) do { \
		if((context->current + (count)) > context->end) { \
			if(rsxContextCallback(context,(count))!=0) return; \
		} \
	} while(0)
#endif

#endif

#endif

#ifndef RSX_FUNCTION_MACROS
#undef RSX_CONTEXT_CURRENT_BEGIN
#undef RSX_FUNC
#undef RSX_FUNC_INTERNAL
#endif
