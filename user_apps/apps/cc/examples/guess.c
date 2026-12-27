#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define MAX 100

int main() {
    int guess = 0, tries = 0;
    srand(time(0));
    int secret = rand() % MAX + 1;

    printf("I picked a number between 1 and %d.\n", MAX);
    while (guess != secret) {
        printf("Your guess: ");
        if (scanf("%d", &guess) != 1) return 1;
        tries++;
        if (guess < secret) printf("Higher!\n");
        else if (guess > secret) printf("Lower!\n");
    }
    printf("Yes! You found it in %d tries.\n", tries);
    return 0;
}
