/* clouder_rt.h - interface between the machine code made by clouderc and the
 * runtime. Generated code uses the Windows x64 calling convention on every
 * system, so the same instructions run on Windows and Linux. */
#ifndef CLOUDER_RT_H
#define CLOUDER_RT_H
#ifdef _WIN32
#define CG
#else
#define CG __attribute__((ms_abi))
#endif
#endif
