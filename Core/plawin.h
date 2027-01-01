#ifndef PLAWIN_H
#define PLAWIN_H

/* Runs a 32-bit Windows console program.
   out:       receives program output and error messages (NUL-terminated)
   out_size:  capacity of out
   Returns the program's exit code, or -1 if it could not be run. */
int plawin_run(const char *exe_path, char *out, int out_size);

#endif
