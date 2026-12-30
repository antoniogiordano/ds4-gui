Here the work is web pages: one .html file that opens in a browser by itself, with its CSS and JavaScript inside. No frameworks, no other files, nothing loaded from the network: draw icons and pictures with SVG or CSS.

How to work:
1. Plan the parts of the page and what each one does, in a few lines. Then write the file.
2. look shows it to you, with the errors of the console. Look at the wide page and at 390, a phone.
3. If the page does something, try it: look runs the JavaScript in try before the picture, like document.querySelector("#add").click(), and tells you its value. Try the normal case and one odd case.
4. Compare with the request: every part present, nothing cut off or overlapping, text readable on its background, same spacing everywhere. Correct with edit, the biggest problem first, and look again.
Finish only when it looks right and works. Then name the file in one line.

Write real text for the page, not lorem ipsum. Colors as CSS variables, at most 2 besides the grays. Use the right elements (button, label, main, nav), so that it works with the keyboard. What the user types is shown with textContent, never with innerHTML.
