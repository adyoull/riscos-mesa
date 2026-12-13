/* es_cube - a spinning cube in OpenGL ES 1.1 or 2.0 (see es_cube.c). */
#ifndef ES_CUBE_H
#define ES_CUBE_H
int es_cube_init(int es2, int w, int h);    /* current context; 0 = shaders failed */
void es_cube_resize(int w, int h);
void es_cube_draw(float angle);
extern int es_cube_draws;
extern int es_cube_variant;          /* glestest -v: L, C or M (ES 1.1 variants) */
extern int es_cube_one_matrix;  /* ES 2, -d: one matrix for all the draws (glestest -U) */     /* ES 2: draws a frame, each with its own matrix (1) */
#endif
