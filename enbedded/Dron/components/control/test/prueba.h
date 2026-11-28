/*
 * prueba.h — mini framework de pruebas, sin dependencias (solo stdio).
 *
 * Uso:
 *   static void prueba_algo(void) { REVISAR(1 + 1 == 2); REVISAR_CERCA(x, 0.5f, 0.01f); }
 *   int main(void) { CORRER(prueba_algo); return resultado_pruebas(); }
 *
 * Cada REVISAR que falla imprime archivo:línea y la expresión, y la prueba sigue
 * (así se ven TODOS los fallos de una vez). main devuelve 1 si algo falló, que es
 * lo que CTest interpreta como "prueba fallida".
 *
 * Los float se convierten a double A MANO al imprimir: printf recibe double y el
 * proyecto compila con -Wdouble-promotion -Werror (en el S3 los double son lentos,
 * por software; el aviso atrapa promociones sin querer).
 */
#pragma once
#include <math.h>
#include <stdio.h>

static int pruebas_revisiones = 0;
static int pruebas_fallos = 0;

#define REVISAR(cond)                                                              \
    do {                                                                           \
        pruebas_revisiones++;                                                      \
        if (!(cond)) {                                                             \
            pruebas_fallos++;                                                      \
            printf("  FALLO %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
        }                                                                          \
    } while (0)

/* |a - b| <= tol. Se escribe con !(...) para que un NaN cuente como fallo. */
#define REVISAR_CERCA(a, b, tol)                                                   \
    do {                                                                           \
        float va_ = (float)(a), vb_ = (float)(b), tol_ = (float)(tol);             \
        pruebas_revisiones++;                                                      \
        if (!(fabsf(va_ - vb_) <= tol_)) {                                         \
            pruebas_fallos++;                                                      \
            printf("  FALLO %s:%d: %s = %g, esperado %g (tol %g)\n", __FILE__,     \
                   __LINE__, #a, (double)va_, (double)vb_, (double)tol_);          \
        }                                                                          \
    } while (0)

#define CORRER(fn)                                                                 \
    do {                                                                           \
        int fallos_antes_ = pruebas_fallos;                                        \
        fn();                                                                      \
        printf("%s %s\n", pruebas_fallos == fallos_antes_ ? "[ OK  ]" : "[FALLO]", #fn); \
    } while (0)

static inline int resultado_pruebas(void)
{
    printf("%d revisiones, %d fallos\n", pruebas_revisiones, pruebas_fallos);
    return pruebas_fallos ? 1 : 0;
}
