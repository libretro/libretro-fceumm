#ifndef _FCEU_FILE_H
#define _FCEU_FILE_H

#include <streams/file_stream.h>

#include "fceu-types.h"

/* A file as it is read, or one the frontend has in memory, which is only
 * borrowed. */
typedef struct {
   RFILE *stream;
   const uint8_t *data;
   uint32_t size;
   uint32_t location;
} FCEUFILE;

/* Room for 'chip' bytes, of which 'size' come from the file, or as many as
 * it has. The rest reads as open bus. */
uint8_t *FCEU_ReadChip(FCEUFILE *fp, uint32_t size, uint32_t chip, uint32_t *got);

FCEUFILE *FCEU_fopen(const char *path, const uint8_t *buffer, size_t bufsize);
int FCEU_fclose(FCEUFILE*);
uint64_t FCEU_fread(void *ptr, size_t size, size_t nmemb, FCEUFILE*);
int FCEU_fseek(FCEUFILE*, long offset, int whence);
uint64_t FCEU_ftell(FCEUFILE*);
int FCEU_read32le(uint32_t *Bufo, FCEUFILE*);
int FCEU_fgetc(FCEUFILE*);
uint64_t FCEU_fgetsize(FCEUFILE*);

#endif
