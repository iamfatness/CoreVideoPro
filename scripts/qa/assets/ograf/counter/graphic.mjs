// CVP QA counter (OGraf lane 2 Tasks 4 and 9). Every requestAnimationFrame
// while playing draws its count as the frame-counter.html code at a corner:
//   row 0 (8 px): 32 blocks of 8x8, bit b of the count at x = 8b (LSB first), white = 1
//   row 1 (8 px): validity pattern, even blocks white, odd blocks black
// The rest of the canvas is transparent. Readers: browser-host-selftest.ps1 -Ograf
// (a BMP dump) and browser-frame-verdict.py --region (a Program recording).
export default class CvpCounter extends HTMLElement {
  async load(params) {
    this.corner = params?.data?.corner ?? 'tl';
    this.playing = false;
    this.count = 0;
    const width = params?.renderCharacteristics?.resolution?.width ?? 1920;
    const height = params?.renderCharacteristics?.resolution?.height ?? 1080;
    this.canvas = document.createElement('canvas');
    this.canvas.width = width;
    this.canvas.height = height;
    this.canvas.style.cssText = 'position:absolute;left:0;top:0;width:100%;height:100%';
    this.appendChild(this.canvas);
    this.g = this.canvas.getContext('2d');
    return { statusCode: 200 };
  }
  origin() {
    const { width, height } = this.canvas;
    const x = this.corner === 'tr' || this.corner === 'br' ? width - 256 : 0;
    const y = this.corner === 'bl' || this.corner === 'br' ? height - 16 : 0;
    return [x, y];
  }
  draw() {
    if (!this.playing) return;
    this.count += 1;
    const [x, y] = this.origin();
    const g = this.g;
    g.fillStyle = '#000';
    g.fillRect(x, y, 256, 16);
    g.fillStyle = '#fff';
    for (let b = 0; b < 32; b += 1) {
      if ((this.count >>> b) & 1) g.fillRect(x + b * 8, y, 8, 8);
      if (b % 2 === 0) g.fillRect(x + b * 8, y + 8, 8, 8);
    }
    requestAnimationFrame(() => this.draw());
  }
  async playAction() {
    if (!this.playing) {
      this.playing = true;
      requestAnimationFrame(() => this.draw());
    }
    return { statusCode: 200, currentStep: 0 };
  }
  async stopAction() {
    this.playing = false;
    this.g.clearRect(0, 0, this.canvas.width, this.canvas.height);
    return { statusCode: 200 };
  }
  async updateAction(params) {
    if (params?.data?.corner) {
      this.g.clearRect(0, 0, this.canvas.width, this.canvas.height);
      this.corner = params.data.corner;
    }
    return { statusCode: 200 };
  }
  async customAction() { return { statusCode: 404, statusMessage: 'no custom actions' }; }
  async dispose() { this.playing = false; }
}
