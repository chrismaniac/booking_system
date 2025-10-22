#include <splashkit.h>
using namespace std;
// Function to add a bonus to the student's score
// 'score' is passed by reference, so the original score variable is updated
void add_bonus(int &score, int bonus)
{
    score += bonus; // add the bonus to the current score
    write_line("Bonus applied. New score: " + to_string(score));
}
// Function to display a student's name and score
// 'name' is passed as const reference (read-only)
void display_student(const string &name, int score)
{
    write_line(name + " scored " + to_string(score));
}
// Function to reset a student's score using a pointer
// If the pointer is valid (not null), reset the value to 0
void reset_score(int *score_ptr)
{
    if (score_ptr != nullptr)
    {
        *score_ptr = 0; // dereference the pointer and set score to 0
        write_line("Score has been reset. New score = " + to_string(*score_ptr));
    }
}
int main()
{
    // Declare a student's name and initial score
    string student_name = "Chris";
    int score = 80;
    // Show initial details
    display_student(student_name, score);
    // Apply a bonus of 15 points
    add_bonus(score, 15);
    // Create a pointer to the score variable
    int *ptr_score = &score;
    // Reset the score using the pointer
    reset_score(ptr_score);
    // Display the updated details (score should now be 0)
    display_student(student_name, *ptr_score);

}
